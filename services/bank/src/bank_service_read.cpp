#include "bank_service.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/bank/mathml_sanitizer.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/status.hpp>

#include "grpc_util.hpp"
#include "mapping.hpp"

namespace cms::bank {
namespace {

constexpr std::int32_t DEFAULT_PAGE_SIZE = 50;
constexpr std::int32_t MAX_PAGE_SIZE = 200;

auto std_error(const Error& error) -> grpc::Status { return rpc::to_grpc_status(error); }

auto to_lower_ascii(std::string_view input) -> std::string {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

auto collect_sanitizer_warnings(std::string_view markdown) -> std::vector<std::string> {
  std::vector<std::string> warnings;
  const std::string lower = to_lower_ascii(markdown);
  if (lower.find("<script") != std::string::npos || lower.find("<style") != std::string::npos ||
      lower.find("<iframe") != std::string::npos || lower.find("<svg") != std::string::npos ||
      lower.find("<form") != std::string::npos || lower.find("<object") != std::string::npos ||
      lower.find("<embed") != std::string::npos) {
    warnings.emplace_back("unsafe HTML elements were removed by the sanitizer");
  }
  if (lower.find("style=") != std::string::npos) {
    warnings.emplace_back("inline style attributes were removed by the sanitizer");
  }
  if (lower.find("javascript:") != std::string::npos ||
      lower.find("vbscript:") != std::string::npos ||
      lower.find("data:text/html") != std::string::npos) {
    warnings.emplace_back("unsafe URL schemes were removed by the sanitizer");
  }
  if (lower.find("onclick=") != std::string::npos || lower.find("onload=") != std::string::npos ||
      lower.find("onerror=") != std::string::npos ||
      lower.find("onmouseover=") != std::string::npos) {
    warnings.emplace_back("inline event handler attributes were removed by the sanitizer");
  }
  return warnings;
}

auto parse_status_filter(cms::v1::TaskStatus status) -> std::string {
  switch (status) {
    case cms::v1::TASK_STATUS_DRAFT:
      return "draft";
    case cms::v1::TASK_STATUS_CERTIFIED:
      return "certified";
    case cms::v1::TASK_STATUS_PUBLISHED:
      return "published";
    case cms::v1::TASK_STATUS_REJECTED:
      return "rejected";
    case cms::v1::TASK_STATUS_UNSPECIFIED:
    default:
      return {};
  }
  return {};
}

}  // namespace

BankGrpcService::BankGrpcService(std::shared_ptr<TaskBankService> bank,
                                 std::shared_ptr<cms::db::PgPool> pool,
                                 std::shared_ptr<BankCache> cache)
    : bank_(std::move(bank)), pool_(std::move(pool)), cache_(std::move(cache)) {}

grpc::Status BankGrpcService::GetTask(grpc::ServerContext* context,
                                      const cms::v1::GetTaskRequest* request,
                                      cms::v1::GetTaskResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  // Request classroom ids are unverified hints; bank has no classroom membership store.
  const std::string task_id = !request->ref().task_id().empty() ? request->ref().task_id()
                                                                 : request->task_slug();
  if (task_id.empty()) {
    return std_error(Error::make(ErrorCode::invalid_argument, "task_id or task_slug is required"));
  }
  if (!request->locale_tag().empty() && !is_valid_locale_tag(request->locale_tag())) {
    return std_error(Error::make(ErrorCode::invalid_argument, "invalid BCP-47 locale_tag"));
  }
  const bool preview = actor->effective_caps.has(cms::authz::Capability::content_write);
  const auto requested_version = request->ref().task_version();
  const auto locale_key = std::to_string(static_cast<int>(request->locale()));
  if (cache_ != nullptr && requested_version > 0 && !preview) {
    auto access = bank_->check_task_access(*actor, task_id, {});
    if (!access.has_value()) {
      return std_error(access.error());
    }
    if (!access->allowed) {
      return std_error(Error::make(ErrorCode::permission_denied, access->reason));
    }
    if (auto cached = cache_->get_task(task_id, requested_version, locale_key,
                                       request->locale_tag(), preview);
        cached.has_value()) {
      if (response->ParseFromString(*cached)) {
        return grpc::Status::OK;
      }
    }
  }
  auto revision = bank_->get_task(*actor, task_id, request->ref().task_version());
  if (!revision.has_value()) {
    return std_error(revision.error());
  }
  fill_task_detail(*revision, request->locale(), request->locale_tag(), response->mutable_task());
  if (cache_ != nullptr && requested_version > 0 && !preview &&
      revision->status == "published" && revision->certification_outcome == "verified") {
    auto serialized = std::string{};
    if (response->SerializeToString(&serialized)) {
      cache_->put_task(task_id, requested_version, locale_key, request->locale_tag(), preview,
                       serialized);
    }
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::ListTasks(grpc::ServerContext* context,
                                        const cms::v1::ListTasksRequest* request,
                                        cms::v1::ListTasksResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (!request->principal_id().empty() && request->principal_id() != actor->principal_id &&
      actor->kind != cms::authz::ActorKind::admin &&
      actor->kind != cms::authz::ActorKind::service) {
    return std_error(Error::make(ErrorCode::permission_denied,
                                 "principal_id does not match the authenticated actor"));
  }
  auto offset = grpc_util::parse_page_offset(request->page().page_token());
  if (!offset.has_value()) {
    return std_error(offset.error());
  }
  const std::int32_t requested_size =
      request->page().page_size() > 0 ? request->page().page_size() : DEFAULT_PAGE_SIZE;
  if (requested_size > MAX_PAGE_SIZE) {
    return std_error(
        Error::make(ErrorCode::invalid_argument, "page_size exceeds maximum"));
  }
  if (!request->locale_tag().empty() && !is_valid_locale_tag(request->locale_tag())) {
    return std_error(Error::make(ErrorCode::invalid_argument, "invalid BCP-47 locale_tag"));
  }
  ListVisibleTasksFilter filter;
  filter.track_id = request->track_id();
  filter.stage_id = request->stage_id();
  filter.topic_ids.assign(request->topic_ids().begin(), request->topic_ids().end());
  filter.min_difficulty = request->min_difficulty();
  filter.max_difficulty = request->max_difficulty();
  filter.search = request->search();
  filter.status = parse_status_filter(request->status());
  filter.principal_id = request->principal_id();
  filter.page_size = requested_size;
  filter.offset = static_cast<std::int32_t>(std::min<std::int64_t>(*offset, 1'000'000));
  filter.locale_tag = request->locale_tag();
  auto page = bank_->list_visible_tasks_page(*actor, filter);
  if (!page.has_value()) {
    return std_error(page.error());
  }
  for (const auto& task : page->tasks) {
    fill_task_summary(task, response->add_tasks());
  }
  response->set_total(page->total);
  const std::int64_t next_offset = *offset + static_cast<std::int64_t>(page->tasks.size());
  if (next_offset < page->total && !page->tasks.empty()) {
    response->mutable_page_info()->set_next_page_token("off:" + std::to_string(next_offset));
    response->mutable_page_info()->set_has_more(true);
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::CheckTaskAccess(grpc::ServerContext* context,
                                              const cms::v1::CheckTaskAccessRequest* request,
                                              cms::v1::CheckTaskAccessResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (!request->actor().id().empty() && request->actor().id() != actor->principal_id) {
    return std_error(Error::make(ErrorCode::permission_denied,
                                 "request actor does not match the authenticated subject"));
  }
  if (request->ref().task_id().empty()) {
    return std_error(Error::make(ErrorCode::invalid_argument, "task_id is required"));
  }
  // Request actor organization and classroom ids are unverified hints; unverified classroom ids
  // are rejected by narrow_classrooms instead of being promoted to memberships.
  std::vector<std::string> requested_rooms(request->classroom_ids().begin(),
                                           request->classroom_ids().end());
  auto result = bank_->check_task_access(*actor, request->ref().task_id(), requested_rooms);
  if (!result.has_value()) {
    return std_error(result.error());
  }
  response->set_allowed(result->allowed);
  response->set_reason(result->reason);
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::ListTracks(grpc::ServerContext* context,
                                         const cms::v1::ListTracksRequest* request,
                                         cms::v1::ListTracksResponse* response) {
  (void)context;
  (void)request;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto tracks = bank_->list_tracks();
  if (!tracks.has_value()) {
    return std_error(tracks.error());
  }
  for (const auto& track : *tracks) {
    auto* item = response->add_tracks();
    item->set_track_id(track.id);
    item->set_title_en(track.title_en);
    item->set_title_th(track.title_th);
    for (const auto& stage : track.stages) {
      auto* stage_item = item->add_stages();
      stage_item->set_stage_id(stage.id);
      stage_item->set_title_en(stage.title_en);
      stage_item->set_title_th(stage.title_th);
      for (const auto& topic : stage.topic_ids) {
        stage_item->add_topic_ids(topic);
      }
      stage_item->set_min_difficulty(stage.min_difficulty);
      stage_item->set_max_difficulty(stage.max_difficulty);
    }
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::GetMasteryProfile(grpc::ServerContext* context,
                                                const cms::v1::GetMasteryProfileRequest* request,
                                                cms::v1::GetMasteryProfileResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  if (cache_ != nullptr && can_read_mastery(*actor, request->principal_id())) {
    if (auto cached = cache_->get_mastery(request->principal_id()); cached.has_value()) {
      if (response->ParseFromString(*cached)) {
        return grpc::Status::OK;
      }
    }
  }
  auto profile = get_mastery_profile(*actor, *pool_, request->principal_id());
  if (!profile.has_value()) {
    return std_error(profile.error());
  }
  fill_glicko_rating(profile->overall, response->mutable_overall());
  for (const auto& topic : profile->topics) {
    auto* item = response->add_topics();
    item->set_topic_id(topic.topic_id);
    fill_glicko_rating(topic.rating, item->mutable_rating());
  }
  if (cache_ != nullptr) {
    auto serialized = std::string{};
    if (response->SerializeToString(&serialized)) {
      cache_->put_mastery(request->principal_id(), serialized);
    }
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::RecommendNextTasks(
    grpc::ServerContext* context, const cms::v1::RecommendNextTasksRequest* request,
    cms::v1::RecommendNextTasksResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  RecommendTasksRequest input;
  input.principal_id =
      request->principal_id().empty() ? actor->principal_id : request->principal_id();
  input.track_id = request->track_id();
  input.stage_id = request->stage_id();
  input.limit = request->limit();
  input.min_solve_probability = request->min_solve_probability();
  input.max_solve_probability = request->max_solve_probability();
  input.classroom_ids.assign(request->classroom_ids().begin(), request->classroom_ids().end());
  input.solved_task_ids.assign(request->solved_task_ids().begin(),
                               request->solved_task_ids().end());
  auto recommendations = recommend_next_tasks(*pool_, *actor, input);
  if (!recommendations.has_value()) {
    return std_error(recommendations.error());
  }
  for (const auto& rec : *recommendations) {
    auto* item = response->add_recommendations();
    TaskSummary summary{.task_id = rec.task.task_id,
                        .task_version = rec.task.task_version,
                        .title_en = rec.task.title_en,
                        .title_th = rec.task.title_th,
                        .difficulty = rec.task.difficulty,
                        .topic_ids = rec.task.topic_ids,
                        .task_kind = rec.task.task_kind,
                        .ownership_mode = rec.task.ownership_mode,
                        .status = rec.task.status,
                        .certification_outcome = rec.task.certification_outcome,
                        .points = rec.task.points,
                        .is_solved = false,
                        .titles = {}};
    fill_task_summary(summary, item->mutable_task());
    item->set_focus_topic_id(rec.focus_topic_id);
    item->set_predicted_solve_probability(rec.predicted_solve_probability);
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::PreviewStatement(
    grpc::ServerContext* context, const cms::v1::PreviewStatementRequest* request,
    cms::v1::PreviewStatementResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (actor->kind == cms::authz::ActorKind::unspecified || actor->principal_id.empty() ||
      !actor->effective_caps.has(cms::authz::Capability::content_write)) {
    return std_error(Error::make(ErrorCode::permission_denied,
                                 "content:write is required to preview task statements"));
  }
  if (!request->locale_tag().empty() && !is_valid_locale_tag(request->locale_tag())) {
    return std_error(Error::make(ErrorCode::invalid_argument, "invalid BCP-47 locale_tag"));
  }
  auto rendered = render_statement_html(request->markdown_source());
  if (!rendered.has_value()) {
    return std_error(rendered.error());
  }
  response->set_sanitized_html(*rendered);
  for (const auto& warning : collect_sanitizer_warnings(request->markdown_source())) {
    response->add_warnings(warning);
  }
  return grpc::Status::OK;
}

}  // namespace cms::bank
