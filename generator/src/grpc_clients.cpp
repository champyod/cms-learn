#include <cms/generate/transport.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <grpcpp/grpcpp.h>

#include <cms/generate/grpc_mapping.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/auth.grpc.pb.h>
#include <cms/v1/bank.grpc.pb.h>
#include <cms/v1/control.grpc.pb.h>

namespace cms::generate {
namespace {

constexpr std::string_view GENERATOR_SUBJECT = "cms-generator";
constexpr std::string_view AUTH_SERVICE = "auth";
constexpr std::size_t MAX_TARGET_LENGTH = 255;
constexpr auto RPC_DEADLINE = std::chrono::seconds(5);
constexpr auto ASSERTION_TTL_SECONDS = 60;

auto is_space_or_control(char character) -> bool {
  const auto byte = static_cast<unsigned char>(character);
  return byte <= 0x20U || byte == 0x7FU;
}

auto endpoint_to_target(std::string_view endpoint) -> Result<std::string> {
  if (endpoint.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "service endpoint is empty"));
  }
  for (const char character : endpoint) {
    if (is_space_or_control(character)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "service endpoint contains whitespace or control bytes"));
    }
  }
  auto authority = endpoint;
  if (const auto scheme_end = endpoint.find("://"); scheme_end != std::string_view::npos) {
    const auto scheme = endpoint.substr(0, scheme_end);
    if (scheme != "https" && scheme != "http") {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "service endpoint scheme must be http or https"));
    }
    authority = endpoint.substr(scheme_end + 3);
  }
  if (authority.find('@') != std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "service endpoint must not carry userinfo"));
  }
  if (authority.find('?') != std::string_view::npos ||
      authority.find('#') != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "service endpoint must not carry a query or fragment"));
  }
  if (const auto slash = authority.find('/'); slash != std::string_view::npos) {
    if (slash + 1 != authority.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "service endpoint must not carry a path"));
    }
    authority = authority.substr(0, slash);
  }
  if (authority.empty() || authority.front() == ':') {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "service endpoint host is empty"));
  }
  if (authority.size() > MAX_TARGET_LENGTH) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "service endpoint host is too long"));
  }
  return std::string{authority};
}

auto mtls_config(const ModelConfig& config) -> cms::rpc::MtlsConfig {
  auto mtls = cms::rpc::MtlsConfig{};
  mtls.cert_path = config.mtls_cert_file;
  mtls.key_path = config.mtls_key_file;
  mtls.ca_bundle_path = config.mtls_ca_file;
  mtls.refresh_interval_seconds = 600;
  mtls.identity = config.mtls_identity;
  return mtls;
}

auto make_service_channel(const ModelConfig& config, std::string_view service,
                          std::string_view endpoint) -> Result<std::shared_ptr<grpc::Channel>> {
  auto target = endpoint_to_target(endpoint);
  if (!target) {
    return std::unexpected(target.error());
  }
  auto channel_config = cms::rpc::ChannelConfig{};
  channel_config.target = *target;
  channel_config.mtls = mtls_config(config);
  channel_config.expected_peer_san = cms::rpc::peer_san_for_service(service);
  channel_config.target_service = std::string{service};
  channel_config.assertion_provider = nullptr;
  return cms::rpc::make_channel(channel_config);
}

struct Channels {
  std::shared_ptr<grpc::Channel> auth;
  std::shared_ptr<grpc::Channel> service;
  std::shared_ptr<cms::rpc::AssertionProvider> assertions;
};

auto make_channels(const ModelConfig& config, std::string_view service, std::string_view endpoint,
                   std::string_view endpoint_variable) -> Result<Channels> {
  if (endpoint.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, std::string{endpoint_variable} + " names no service endpoint"));
  }
  if (config.auth_endpoint.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMS_AUTH_ENDPOINT names no service endpoint"));
  }
  auto auth = make_service_channel(config, AUTH_SERVICE, config.auth_endpoint);
  if (!auth) {
    return std::unexpected(auth.error());
  }
  auto channel = make_service_channel(config, service, endpoint);
  if (!channel) {
    return std::unexpected(channel.error());
  }
  auto assertions = std::make_shared<cms::rpc::AuthAssertionProvider>(
      cms::rpc::AuthAssertionProvider::Options{.auth_channel = *auth,
                                               .ttl_seconds = ASSERTION_TTL_SECONDS});
  return Channels{.auth = std::move(*auth),
                  .service = std::move(*channel),
                  .assertions = std::move(assertions)};
}

auto stamp(grpc::ClientContext& context, cms::rpc::AssertionProvider& assertions,
           std::string_view target_service, std::vector<std::string> caps) -> Result<void> {
  auto options = cms::rpc::OutgoingCallOptions{};
  options.target_service = std::string{target_service};
  options.subject.sub = std::string{GENERATOR_SUBJECT};
  options.subject.actor_kind = "service";
  options.subject.caps = std::move(caps);
  return cms::rpc::stamp_outgoing_metadata(context, assertions, options);
}

class GrpcBankClient final : public BankClient {
 public:
  GrpcBankClient(std::shared_ptr<grpc::Channel> channel,
                 std::shared_ptr<cms::rpc::AssertionProvider> assertions)
      : stub_(cms::v1::BankService::NewStub(std::move(channel))),
        assertions_(std::move(assertions)) {}

  auto task_facts(std::string_view task_id, std::int32_t task_version)
      -> Result<TaskFacts> override {
    if (task_id.empty() || task_version <= 0) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "task_facts names a task id and a positive task version"));
    }
    return fetch_task(std::string{task_id}, task_version);
  }

  auto latest_task(std::string_view task_id) -> Result<TaskFacts> override {
    if (task_id.empty()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "latest_task names no task id"));
    }
    return fetch_task(std::string{task_id}, 0);
  }

  auto record_certification(const CertificationRecord& record)
      -> Result<CertificationReceipt> override {
    auto outcome = certification_outcome_to_proto(record.outcome);
    if (!outcome) {
      return std::unexpected(outcome.error());
    }
    auto context = grpc::ClientContext{};
    context.set_deadline(std::chrono::system_clock::now() + RPC_DEADLINE);
    if (auto stamped = stamp(context, *assertions_, "bank", bank_caps()); !stamped) {
      return std::unexpected(stamped.error());
    }
    auto request = cms::v1::RecordCertificationRequest{};
    request.set_idempotency_key(record.idempotency_key);
    request.mutable_ref()->set_task_id(record.task_id);
    request.mutable_ref()->set_task_version(record.task_version);
    request.set_outcome(*outcome);
    request.set_commit_id(record.commit_id);
    request.set_checks_json(record.checks_json);
    request.set_evidence_json(record.evidence_json);
    request.set_judge_run_id(record.judge_run_id);
    auto response = cms::v1::RecordCertificationResponse{};
    const auto status = stub_->RecordCertification(&context, request, &response);
    if (!status.ok()) {
      return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    const auto named = certification_outcome_name(response.outcome());
    if (named.empty()) {
      return std::unexpected(Error::make(
          ErrorCode::unavailable, "bank returned a certification with no verified or failed outcome"));
    }
    return CertificationReceipt{.certification_id = response.certification_id(),
                                .outcome = std::string{named}};
  }

  auto latest_certification(std::string_view task_id, std::int32_t task_version)
      -> Result<std::optional<StoredCertification>> override {
    if (task_id.empty() || task_version <= 0) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "latest_certification names a task id and a positive version"));
    }
    auto detail = fetch_detail(std::string{task_id}, task_version);
    if (!detail) {
      return std::unexpected(detail.error());
    }
    const auto outcome = detail->summary().certification();
    if (outcome == cms::v1::CERTIFICATION_OUTCOME_PENDING ||
        outcome == cms::v1::CERTIFICATION_OUTCOME_UNSPECIFIED) {
      return std::optional<StoredCertification>{};
    }
    const auto named = certification_outcome_name(outcome);
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "BankService.GetTask reports certification \"" + std::string{named} + "\" but " +
            std::string{BANK_CERTIFICATION_DETAILS_GAP}));
  }

 private:
  static auto bank_caps() -> std::vector<std::string> {
    return {"content:read", "content:write", "content:publish"};
  }

  auto fetch_detail(std::string task_id, std::int32_t task_version)
      -> Result<cms::v1::TaskDetail> {
    auto context = grpc::ClientContext{};
    context.set_deadline(std::chrono::system_clock::now() + RPC_DEADLINE);
    if (auto stamped = stamp(context, *assertions_, "bank", bank_caps()); !stamped) {
      return std::unexpected(stamped.error());
    }
    auto request = cms::v1::GetTaskRequest{};
    request.mutable_ref()->set_task_id(std::move(task_id));
    request.mutable_ref()->set_task_version(task_version);
    request.set_locale(cms::v1::LOCALE_EN);
    auto response = cms::v1::GetTaskResponse{};
    const auto status = stub_->GetTask(&context, request, &response);
    if (!status.ok()) {
      return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (!response.has_task()) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "bank returned no task detail"));
    }
    return response.task();
  }

  auto fetch_task(std::string task_id, std::int32_t task_version) -> Result<TaskFacts> {
    auto detail = fetch_detail(std::move(task_id), task_version);
    if (!detail) {
      return std::unexpected(detail.error());
    }
    return task_facts_from_detail(*detail);
  }

  std::unique_ptr<cms::v1::BankService::Stub> stub_;
  std::shared_ptr<cms::rpc::AssertionProvider> assertions_;
};

class GrpcControlClient final : public ControlClient {
 public:
  GrpcControlClient(std::shared_ptr<grpc::Channel> channel,
                    std::shared_ptr<cms::rpc::AssertionProvider> assertions)
      : stub_(cms::v1::ControlService::NewStub(std::move(channel))),
        assertions_(std::move(assertions)) {}

  auto active_snapshot() -> Result<ActiveSnapshot> override {
    auto context = grpc::ClientContext{};
    context.set_deadline(std::chrono::system_clock::now() + RPC_DEADLINE);
    if (auto stamped = stamp(context, *assertions_, "control", {"settings:read"}); !stamped) {
      return std::unexpected(stamped.error());
    }
    auto request = cms::v1::GetActiveSnapshotRequest{};
    request.set_known_version(0);
    auto response = cms::v1::GetActiveSnapshotResponse{};
    const auto status = stub_->GetActiveSnapshot(&context, request, &response);
    if (!status.ok()) {
      return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    return active_snapshot_from_proto(response);
  }

  auto effective_model() -> Result<ModelRecord> override {
    auto snapshot = active_snapshot();
    if (!snapshot) {
      return std::unexpected(snapshot.error());
    }
    return std::unexpected(
        Error::make(ErrorCode::not_found, CONTROL_MODEL_RECORD_GAP));
  }

 private:
  std::unique_ptr<cms::v1::ControlService::Stub> stub_;
  std::shared_ptr<cms::rpc::AssertionProvider> assertions_;
};

}  // namespace

auto make_bank_client(const ModelConfig& config) -> Result<std::unique_ptr<BankClient>> {
  auto channels =
      make_channels(config, "bank", config.bank_endpoint, "CMSLEARN_BANK_ENDPOINT");
  if (!channels) {
    return std::unexpected(channels.error());
  }
  return std::unique_ptr<BankClient>{
      std::make_unique<GrpcBankClient>(std::move(channels->service), std::move(channels->assertions))};
}

auto make_control_client(const ModelConfig& config) -> Result<std::unique_ptr<ControlClient>> {
  auto channels =
      make_channels(config, "control", config.control_endpoint, "CMSLEARN_CONTROL_ENDPOINT");
  if (!channels) {
    return std::unexpected(channels.error());
  }
  return std::unique_ptr<ControlClient>{std::make_unique<GrpcControlClient>(
      std::move(channels->service), std::move(channels->assertions))};
}

}  // namespace cms::generate
