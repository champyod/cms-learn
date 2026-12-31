#include "bank_service.hpp"

#include <array>
#include <charconv>
#include <string>
#include <utility>
#include <vector>

#include <cms/bank/task_manifest.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/status.hpp>

#include "grpc_util.hpp"
#include "mapping.hpp"

namespace cms::bank {
namespace {

auto std_error(const Error& error) -> grpc::Status { return rpc::to_grpc_status(error); }

auto certification_outcome_to_string(cms::v1::CertificationOutcome outcome) -> std::string {
  if (outcome == cms::v1::CERTIFICATION_OUTCOME_VERIFIED) {
    return "verified";
  }
  if (outcome == cms::v1::CERTIFICATION_OUTCOME_FAILED) {
    return "failed";
  }
  return {};
}

auto scope_kind_to_string(cms::v1::VisibilityScopeKind kind) -> std::string {
  switch (kind) {
    case cms::v1::VISIBILITY_SCOPE_KIND_PUBLIC:
      return "public";
    case cms::v1::VISIBILITY_SCOPE_KIND_ORGANIZATION:
      return "organization";
    case cms::v1::VISIBILITY_SCOPE_KIND_CLASSROOM:
      return "classroom";
    case cms::v1::VISIBILITY_SCOPE_KIND_PRINCIPAL:
      return "principal";
    case cms::v1::VISIBILITY_SCOPE_KIND_UNSPECIFIED:
    default:
      return {};
  }
  return {};
}

auto examples_from_proto(const google::protobuf::RepeatedPtrField<cms::v1::ExampleCase>& input)
    -> std::vector<ManifestExample> {
  std::vector<ManifestExample> out;
  out.reserve(static_cast<std::size_t>(input.size()));
  for (const auto& item : input) {
    out.push_back(ManifestExample{item.input(), item.output()});
  }
  return out;
}

auto subtasks_from_proto(const google::protobuf::RepeatedPtrField<cms::v1::SubtaskSpec>& input)
    -> std::vector<ManifestSubtask> {
  std::vector<ManifestSubtask> out;
  out.reserve(static_cast<std::size_t>(input.size()));
  for (const auto& item : input) {
    ManifestSubtask spec;
    spec.position = item.position();
    spec.points = item.points();
    spec.test_count = item.test_count();
    spec.depends_on_positions.assign(item.depends_on_positions().begin(),
                                     item.depends_on_positions().end());
    out.push_back(std::move(spec));
  }
  return out;
}

}  // namespace

grpc::Status BankGrpcService::ImportGitTask(grpc::ServerContext* context,
                                            const cms::v1::ImportGitTaskRequest* request,
                                            cms::v1::ImportGitTaskResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  auto manifest = parse_task_manifest(request->manifest_json());
  if (!manifest.has_value()) {
    return std_error(manifest.error());
  }
  if (!request->task_id().empty() && request->task_id() != manifest->task_id) {
    return std_error(
        Error::make(ErrorCode::invalid_argument, "task_id does not match manifest id"));
  }
  ImportGitTaskInput input;
  input.idempotency_key = request->idempotency_key();
  input.task_id = manifest->task_id;
  input.git_commit_sha = request->git_commit_sha();
  input.origin = manifest->origin;
  input.task_kind = manifest->task_kind;
  input.checker_kind = manifest->checker_kind;
  input.title_en = manifest->title_en;
  input.title_th = manifest->title_th;
  input.difficulty = manifest->difficulty;
  input.topic_ids = manifest->topic_ids;
  input.time_limit_ms = manifest->time_limit_ms;
  input.memory_used_limit_mb = manifest->memory_used_limit_mb;
  input.memory_reserved_limit_mb = manifest->memory_reserved_limit_mb;
  input.points = manifest->points;
  input.allowed_languages = manifest->allowed_languages;
  input.subtasks_json = manifest->subtasks_json;
  input.statement_en_markdown = manifest->statement_en_markdown;
  input.statement_th_markdown = manifest->statement_th_markdown;
  input.examples_json = encode_examples_json(manifest->examples);
  input.starter_source = manifest->starter_source;
  input.archive_bucket = request->archive_ref().bucket();
  input.archive_key = request->archive_ref().key();
  input.archive_sha256 = request->archive_ref().sha256_hex();
  input.archive_size_bytes = request->archive_ref().size_bytes();
  input.content_hash_sha256 = request->content_hash_sha256().empty()
                                  ? request->archive_ref().sha256_hex()
                                  : request->content_hash_sha256();
  auto result = bank_->import_git_task(*actor, input);
  if (!result.has_value()) {
    return std_error(result.error());
  }
  response->mutable_ref()->set_task_id(result->task_id);
  response->mutable_ref()->set_task_version(result->task_version);
  response->set_unchanged(result->unchanged);
  if (cache_ != nullptr) {
    cache_->invalidate_bank_namespace();
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::UpsertDraftRevision(
    grpc::ServerContext* context, const cms::v1::UpsertDraftRevisionRequest* request,
    cms::v1::UpsertDraftRevisionResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  auto task_kind = grpc_util::parse_task_kind(request->task_kind());
  if (!task_kind.has_value()) {
    return std_error(task_kind.error());
  }
  auto checker_kind = grpc_util::parse_checker_kind(request->checker_kind());
  if (!checker_kind.has_value()) {
    return std_error(checker_kind.error());
  }
  auto origin = grpc_util::parse_origin(request->origin());
  if (!origin.has_value()) {
    return std_error(origin.error());
  }
  std::vector<std::string> languages;
  for (const auto language : request->allowed_languages()) {
    auto token = grpc_util::parse_language_id(static_cast<cms::v1::LanguageId>(language));
    if (!token.has_value()) {
      return std_error(token.error());
    }
    languages.push_back(*token);
  }
  DraftRevisionInput input;
  input.idempotency_key = request->idempotency_key();
  input.task_id = request->task_id();
  input.origin = *origin;
  input.task_kind = *task_kind;
  input.checker_kind = *checker_kind;
  input.title_en = request->title_en();
  input.title_th = request->title_th();
  input.difficulty = request->difficulty();
  input.topic_ids.assign(request->topic_ids().begin(), request->topic_ids().end());
  input.time_limit_ms = request->time_limit_ms();
  input.memory_used_limit_mb = request->memory_used_limit_mb();
  input.memory_reserved_limit_mb = request->memory_reserved_limit_mb();
  input.points = request->points();
  input.allowed_languages = std::move(languages);
  input.subtasks_json =
      encode_subtasks_json(subtasks_from_proto(request->subtasks()));
  input.statement_en_markdown = request->statement_en_markdown();
  input.statement_th_markdown = request->statement_th_markdown();
  input.examples_json =
      encode_examples_json(examples_from_proto(request->examples()));
  input.starter_source = request->starter_source();
  input.archive_bucket = request->archive_ref().bucket();
  input.archive_key = request->archive_ref().key();
  input.archive_sha256 = request->archive_ref().sha256_hex();
  input.archive_size_bytes = request->archive_ref().size_bytes();
  input.content_hash_sha256 = request->content_hash_sha256();
  for (const auto& translation : request->translations()) {
    input.translations.push_back(TaskTranslationInput{
        .locale_tag = translation.locale_tag(),
        .title = translation.title(),
        .statement_markdown = translation.statement_markdown(),
    });
  }
  auto revision = bank_->upsert_draft_revision(*actor, input);
  if (!revision.has_value()) {
    return std_error(revision.error());
  }
  response->mutable_ref()->set_task_id(revision->task_id);
  response->mutable_ref()->set_task_version(revision->task_version);
  if (cache_ != nullptr) {
    cache_->invalidate_bank_namespace();
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::RecordCertification(
    grpc::ServerContext* context, const cms::v1::RecordCertificationRequest* request,
    cms::v1::RecordCertificationResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  const std::string outcome = certification_outcome_to_string(request->outcome());
  if (outcome.empty()) {
    return std_error(
        Error::make(ErrorCode::invalid_argument, "certification outcome must be verified or failed"));
  }
  RecordCertificationInput input;
  input.idempotency_key = request->idempotency_key();
  input.task_id = request->ref().task_id();
  input.task_version = request->ref().task_version();
  input.outcome = outcome;
  input.commit_id = request->commit_id();
  input.judge_run_id = request->judge_run_id();
  input.checks_json = request->checks_json();
  input.evidence_json = request->evidence_json();
  auto result = bank_->record_certification(*actor, input);
  if (!result.has_value()) {
    return std_error(result.error());
  }
  response->set_certification_id(result->certification_id);
  response->set_outcome(result->outcome == "verified"
                            ? cms::v1::CERTIFICATION_OUTCOME_VERIFIED
                            : cms::v1::CERTIFICATION_OUTCOME_FAILED);
  if (cache_ != nullptr) {
    cache_->invalidate_bank_namespace();
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::ApproveTask(grpc::ServerContext* context,
                                          const cms::v1::ApproveTaskRequest* request,
                                          cms::v1::ApproveTaskResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  auto result = bank_->approve_task(*actor, request->ref().task_id(),
                                    request->ref().task_version(), request->idempotency_key());
  if (!result.has_value()) {
    return std_error(result.error());
  }
  response->set_approved(result->approved);
  auto approved_at = grpc_util::timestamp_from_pg_text(result->approved_at);
  if (!approved_at.has_value()) {
    return std_error(approved_at.error());
  }
  *response->mutable_approved_at() = *approved_at;
  if (cache_ != nullptr) {
    cache_->invalidate_bank_namespace();
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::PublishTask(grpc::ServerContext* context,
                                          const cms::v1::PublishTaskRequest* request,
                                          cms::v1::PublishTaskResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  auto result = bank_->publish_task(*actor, request->ref().task_id(),
                                    request->ref().task_version(), call->request_id,
                                    call->traceparent, request->idempotency_key());
  if (!result.has_value()) {
    return std_error(result.error());
  }
  response->set_status(cms::v1::TASK_STATUS_PUBLISHED);
  auto published_at = grpc_util::timestamp_from_pg_text(result->published_at);
  if (!published_at.has_value()) {
    return std_error(published_at.error());
  }
  *response->mutable_published_at() = *published_at;
  if (cache_ != nullptr) {
    cache_->invalidate_bank_namespace();
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::SetVisibilityGrant(
    grpc::ServerContext* context, const cms::v1::SetVisibilityGrantRequest* request,
    cms::v1::SetVisibilityGrantResponse* response) {
  (void)context;
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  const std::string scope_kind = scope_kind_to_string(request->scope_kind());
  if (scope_kind.empty()) {
    return std_error(Error::make(ErrorCode::invalid_argument, "invalid scope_kind"));
  }
  VisibilityGrantInput input;
  input.idempotency_key = request->idempotency_key();
  input.task_id = request->task_id();
  input.scope_kind = scope_kind;
  input.scope_id = request->scope_id();
  input.allow = request->allow();
  auto result = bank_->set_visibility_grant(*actor, input);
  if (!result.has_value()) {
    return std_error(result.error());
  }
  response->set_grant_id(*result);
  if (cache_ != nullptr) {
    cache_->invalidate_bank_namespace();
  }
  return grpc::Status::OK;
}

grpc::Status BankGrpcService::RecordOutcomeForMastery(
    grpc::ServerContext* context, const cms::v1::RecordOutcomeForMasteryRequest* request,
    cms::v1::RecordOutcomeForMasteryResponse* response) {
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
  RecordMasteryOutcomeInput input;
  input.idempotency_key = request->idempotency_key();
  input.caller_service = actor->service_name;
  input.principal_id = request->principal_id();
  input.task_id = request->ref().task_id();
  input.task_version = request->ref().task_version();
  input.normalized_score = request->normalized_score();
  auto result = record_outcome_for_mastery(*actor, *pool_, input);
  if (!result.has_value()) {
    return std_error(result.error());
  }
  fill_glicko_rating(result->updated_overall, response->mutable_updated_overall());
  for (const auto& topic : result->updated_topics) {
    auto* item = response->add_updated_topics();
    item->set_topic_id(topic.topic_id);
    fill_glicko_rating(topic.rating, item->mutable_rating());
  }
  if (cache_ != nullptr) {
    cache_->invalidate_mastery(input.principal_id);
  }
  return grpc::Status::OK;
}

}  // namespace cms::bank
