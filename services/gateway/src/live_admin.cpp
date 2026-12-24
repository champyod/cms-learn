#include "live_common.hpp"

#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/rpc/status.hpp>
#include <cms/v1/auth.grpc.pb.h>
#include <cms/v1/bank.grpc.pb.h>
#include <cms/v1/classroom.grpc.pb.h>
#include <cms/v1/control.grpc.pb.h>
#include <cms/v1/submission.grpc.pb.h>

namespace cms::gateway::live_detail {
namespace {

constexpr std::int32_t ACCOUNT_PAGE_SIZE = 100;
constexpr std::size_t MAX_ACCOUNT_PAGES = 20;
constexpr std::int64_t DEFAULT_AUDIT_LIMIT = 50;
constexpr std::int64_t MAX_AUDIT_LIMIT = 200;

std::string probe_state(bool healthy) { return healthy ? "ok" : "down"; }

class LiveAdminClient final : public AdminClient {
 public:
  explicit LiveAdminClient(SharedChannels channels)
      : channels_(std::move(channels)),
        auth_stub_(cms::v1::AuthService::NewStub(channels_.auth)),
        control_stub_(cms::v1::ControlService::NewStub(channels_.control)),
        bank_stub_(cms::v1::BankService::NewStub(channels_.bank)),
        classroom_stub_(cms::v1::ClassroomService::NewStub(channels_.classroom)),
        submission_stub_(cms::v1::SubmissionService::NewStub(channels_.submission)) {}

  Task<Result<AdminOverview>> overview(const SessionActor& actor) override {
    if (!is_admin_step_up(actor)) {
      co_return std::unexpected(
          Error::make(ErrorCode::permission_denied, "admin step-up required"));
    }
    cms::v1::GetAccountStatsResponse stats;
    CallContext stats_context_holder;
    auto& stats_context = stats_context_holder.context();
    if (auto error = prepare(stats_context, actor, "auth"); error.has_value()) {
      co_return std::unexpected(*error);
    }
    auto stats_status = auth_stub_->GetAccountStats(&stats_context, cms::v1::GetAccountStatsRequest{},
                                                    &stats);
    if (!stats_status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(stats_status));
    }
    cms::v1::GetActiveSnapshotResponse snapshot;
    CallContext snapshot_context_holder;
    auto& snapshot_context = snapshot_context_holder.context();
    if (auto error = prepare(snapshot_context, actor, "control"); error.has_value()) {
      co_return std::unexpected(*error);
    }
    auto snapshot_status = control_stub_->GetActiveSnapshot(
        &snapshot_context, cms::v1::GetActiveSnapshotRequest{}, &snapshot);
    if (!snapshot_status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(snapshot_status));
    }
    cms::v1::ListAuditEntriesResponse audit;
    CallContext audit_context_holder;
    auto& audit_context = audit_context_holder.context();
    if (auto error = prepare(audit_context, actor, "control"); error.has_value()) {
      co_return std::unexpected(*error);
    }
    cms::v1::ListAuditEntriesRequest audit_request;
    audit_request.mutable_page()->set_page_size(1);
    auto audit_status = control_stub_->ListAuditEntries(&audit_context, audit_request, &audit);
    if (!audit_status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(audit_status));
    }
    AdminOverview mapped;
    mapped.pending_accounts = stats.pending_count();
    mapped.active_accounts = stats.active_count();
    mapped.config_version = snapshot.active_version();
    mapped.audit_rows = audit.total();
    mapped.services = collect_health(actor);
    co_return mapped;
  }

  Task<Result<std::vector<AccountRow>>> accounts(const SessionActor& actor) override {
    if (!is_admin_step_up(actor)) {
      co_return std::unexpected(
          Error::make(ErrorCode::permission_denied, "admin step-up required"));
    }
    std::vector<AccountRow> rows;
    std::string page_token;
    for (std::size_t page_index = 0; page_index < MAX_ACCOUNT_PAGES; ++page_index) {
      cms::v1::ListAccountsRequest request;
      request.mutable_page()->set_page_size(ACCOUNT_PAGE_SIZE);
      if (!page_token.empty()) {
        request.mutable_page()->set_page_token(page_token);
      }
      cms::v1::ListAccountsResponse response;
      CallContext context_holder;
      auto& context = context_holder.context();
      if (auto error = prepare(context, actor, "auth"); error.has_value()) {
        co_return std::unexpected(*error);
      }
      const auto status = auth_stub_->ListAccounts(&context, request, &response);
      if (!status.ok()) {
        co_return std::unexpected(cms::rpc::from_grpc_status(status));
      }
      for (const auto& account : response.accounts()) {
        AccountRow row;
        row.id = account.principal_id();
        row.email = account.email();
        row.display_name = account.display_name();
        row.role = account_role_token(account.role());
        row.status = account_status_token(account.status());
        row.organisation = account.organization_name().empty() ? account.organization_id()
                                                               : account.organization_name();
        row.is_external = account.is_external();
        rows.push_back(std::move(row));
      }
      const std::string next = response.page_info().next_page_token();
      if (!response.page_info().has_more() || next.empty() || next == page_token) {
        break;
      }
      page_token = next;
    }
    co_return rows;
  }

  Task<Result<std::vector<SettingRow>>> settings(const SessionActor& actor) override {
    if (!is_admin_step_up(actor)) {
      co_return std::unexpected(
          Error::make(ErrorCode::permission_denied, "admin step-up required"));
    }
    cms::v1::GetActiveSnapshotResponse snapshot;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto error = prepare(context, actor, "control"); error.has_value()) {
      co_return std::unexpected(*error);
    }
    cms::v1::GetActiveSnapshotRequest request;
    request.set_known_version(0);
    const auto status = control_stub_->GetActiveSnapshot(&context, request, &snapshot);
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    std::vector<SettingRow> rows;
    for (const auto& setting : snapshot.settings()) {
      rows.push_back(SettingRow{setting.key(), setting.value_json(), snapshot.active_version()});
    }
    co_return rows;
  }

  Task<Result<std::vector<AuditRow>>> audit(const SessionActor& actor,
                                            std::int64_t limit) override {
    if (!is_admin_step_up(actor)) {
      co_return std::unexpected(
          Error::make(ErrorCode::permission_denied, "admin step-up required"));
    }
    std::int64_t page_size = limit <= 0 ? DEFAULT_AUDIT_LIMIT : limit;
    if (page_size > MAX_AUDIT_LIMIT) {
      page_size = MAX_AUDIT_LIMIT;
    }
    cms::v1::ListAuditEntriesRequest request;
    request.mutable_page()->set_page_size(static_cast<std::int32_t>(page_size));
    cms::v1::ListAuditEntriesResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto error = prepare(context, actor, "control"); error.has_value()) {
      co_return std::unexpected(*error);
    }
    const auto status = control_stub_->ListAuditEntries(&context, request, &response);
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    std::vector<AuditRow> rows;
    for (const auto& entry : response.entries()) {
      AuditRow row;
      row.id = std::to_string(entry.seq());
      row.actor = !entry.actor().id().empty() ? entry.actor().id()
                  : !entry.source_service().empty() ? entry.source_service()
                                                     : "system";
      row.action = entry.action();
      row.target = entry.target_kind() == "config"
                       ? "config"
                       : (!entry.target_id().empty() ? entry.target_id() : entry.target_kind());
      row.at = rfc3339_from_timestamp(entry.recorded_at());
      rows.push_back(std::move(row));
    }
    co_return rows;
  }

 private:
  static bool is_admin_step_up(const SessionActor& actor) {
    return actor.kind == ActorKind::admin && actor.has_step_up;
  }

  std::optional<Error> prepare(grpc::ClientContext& context, const SessionActor& actor,
                               std::string_view target) {
    if (auto stamped = stamp_call(context, *channels_.assertions, target, subject_for(actor));
        !stamped) {
      return stamped.error();
    }
    return std::nullopt;
  }

  template <class Call>
  bool probe(const SessionActor& actor, std::string_view target, Call&& call) {
    CallContext context_holder;
    auto& context = context_holder.context();
    if (prepare(context, actor, target).has_value()) {
      return false;
    }
    context.set_deadline(std::chrono::system_clock::now() +
                         std::chrono::milliseconds(HEALTH_DEADLINE_MILLISECONDS));
    const auto status = call(context);
    const auto code = status.error_code();
    return code != grpc::StatusCode::UNAVAILABLE &&
           code != grpc::StatusCode::DEADLINE_EXCEEDED;
  }

  bool probe_bank(const SessionActor& actor) {
    cms::v1::ListTasksRequest request;
    request.mutable_page()->set_page_size(1);
    cms::v1::ListTasksResponse response;
    return probe(actor, "bank", [&](grpc::ClientContext& context) {
      return bank_stub_->ListTasks(&context, request, &response);
    });
  }

  bool probe_classroom(const SessionActor& actor) {
    cms::v1::ListClassroomsRequest request;
    request.mutable_page()->set_page_size(1);
    cms::v1::ListClassroomsResponse response;
    return probe(actor, "classroom", [&](grpc::ClientContext& context) {
      return classroom_stub_->ListClassrooms(&context, request, &response);
    });
  }

  bool probe_submission(const SessionActor& actor) {
    cms::v1::ListSubmissionsRequest request;
    request.set_principal_id(actor.principal_id);
    request.mutable_page()->set_page_size(1);
    cms::v1::ListSubmissionsResponse response;
    return probe(actor, "submission", [&](grpc::ClientContext& context) {
      return submission_stub_->ListSubmissions(&context, request, &response);
    });
  }

  std::vector<std::pair<std::string, std::string>> collect_health(const SessionActor& actor) {
    auto bank = std::async(std::launch::async, [this, actor]() { return probe_bank(actor); });
    auto classroom =
        std::async(std::launch::async, [this, actor]() { return probe_classroom(actor); });
    auto submission =
        std::async(std::launch::async, [this, actor]() { return probe_submission(actor); });
    std::vector<std::pair<std::string, std::string>> services;
    services.emplace_back("auth", "ok");
    services.emplace_back("bank", probe_state(bank.get()));
    services.emplace_back("classroom", probe_state(classroom.get()));
    services.emplace_back("submission", probe_state(submission.get()));
    services.emplace_back("control", "ok");
    return services;
  }

  SharedChannels channels_;
  std::unique_ptr<cms::v1::AuthService::Stub> auth_stub_;
  std::unique_ptr<cms::v1::ControlService::Stub> control_stub_;
  std::unique_ptr<cms::v1::BankService::Stub> bank_stub_;
  std::unique_ptr<cms::v1::ClassroomService::Stub> classroom_stub_;
  std::unique_ptr<cms::v1::SubmissionService::Stub> submission_stub_;
};

}  // namespace

std::unique_ptr<AdminClient> make_live_admin_client(const SharedChannels& channels) {
  return std::make_unique<LiveAdminClient>(channels);
}

}  // namespace cms::gateway::live_detail
