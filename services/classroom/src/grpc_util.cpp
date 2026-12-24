#include "grpc_util.hpp"

#include <cstdint>
#include <string>
#include <utility>

namespace cms::classroom::grpc_util {

auto actor_from_call(const rpc::VerifiedCall& call) -> Result<authz::ActorContext> {
  authz::ActorContext actor;
  actor.principal_id = call.claims.sub;
  auto kind = authz::parse_actor_kind(call.claims.actor_kind);
  if (!kind.has_value()) {
    return std::unexpected(kind.error());
  }
  actor.kind = *kind;
  if (actor.kind == authz::ActorKind::service) {
    actor.service_name = call.caller_service;
  }
  for (const auto& cap_name : call.claims.caps) {
    auto cap = authz::parse_capability(cap_name);
    if (!cap.has_value()) {
      return std::unexpected(cap.error());
    }
    actor.effective_caps.grant(*cap);
  }
  return actor;
}

auto timestamp_from_us(std::int64_t epoch_us) -> google::protobuf::Timestamp {
  google::protobuf::Timestamp timestamp;
  std::int64_t seconds = epoch_us / 1'000'000;
  std::int64_t micros = epoch_us % 1'000'000;
  if (micros < 0) {
    micros += 1'000'000;
    seconds -= 1;
  }
  timestamp.set_seconds(seconds);
  timestamp.set_nanos(static_cast<std::int32_t>(micros * 1000));
  return timestamp;
}

auto optional_us_from_timestamp(const google::protobuf::Timestamp& timestamp,
                                bool has_timestamp) -> Result<std::optional<std::int64_t>> {
  if (!has_timestamp) {
    return std::optional<std::int64_t>{};
  }
  if (timestamp.nanos() < 0 || timestamp.nanos() > 999'999'999) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "timestamp nanos out of range"));
  }
  return std::optional<std::int64_t>{timestamp.seconds() * 1'000'000 +
                                     timestamp.nanos() / 1000};
}

auto page_request(const cms::v1::PageRequest& page) -> PageRequest {
  return PageRequest{.page_size = page.page_size(), .page_token = page.page_token()};
}

void fill_page_info(const PageInfo& source, cms::v1::PageInfo* target) {
  target->set_next_page_token(source.next_page_token);
  target->set_has_more(source.has_more);
}

auto parse_role(cms::v1::ClassroomRole role) -> Result<ClassroomRole> {
  switch (role) {
    case cms::v1::CLASSROOM_ROLE_OWNER:
      return ClassroomRole::owner;
    case cms::v1::CLASSROOM_ROLE_TEACHER:
      return ClassroomRole::teacher;
    case cms::v1::CLASSROOM_ROLE_LEARNER:
      return ClassroomRole::learner;
    case cms::v1::CLASSROOM_ROLE_UNSPECIFIED:
    default:
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid classroom role"));
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid classroom role"));
}

auto to_proto_role(ClassroomRole role) -> cms::v1::ClassroomRole {
  switch (role) {
    case ClassroomRole::owner:
      return cms::v1::CLASSROOM_ROLE_OWNER;
    case ClassroomRole::teacher:
      return cms::v1::CLASSROOM_ROLE_TEACHER;
    case ClassroomRole::learner:
      return cms::v1::CLASSROOM_ROLE_LEARNER;
    default:
      return cms::v1::CLASSROOM_ROLE_UNSPECIFIED;
  }
  return cms::v1::CLASSROOM_ROLE_UNSPECIFIED;
}

auto parse_late_policy(cms::v1::LatePolicyKind policy) -> LatePolicy {
  switch (policy) {
    case cms::v1::LATE_POLICY_KIND_DISALLOW:
      return LatePolicy::disallow;
    case cms::v1::LATE_POLICY_KIND_PENALTY_PER_DAY:
      return LatePolicy::penalty_per_day;
    case cms::v1::LATE_POLICY_KIND_ALLOW_FULL:
    case cms::v1::LATE_POLICY_KIND_UNSPECIFIED:
    default:
      return LatePolicy::allow_full;
  }
  return LatePolicy::allow_full;
}

auto to_proto_late_policy(LatePolicy policy) -> cms::v1::LatePolicyKind {
  switch (policy) {
    case LatePolicy::disallow:
      return cms::v1::LATE_POLICY_KIND_DISALLOW;
    case LatePolicy::allow_full:
      return cms::v1::LATE_POLICY_KIND_ALLOW_FULL;
    case LatePolicy::penalty_per_day:
      return cms::v1::LATE_POLICY_KIND_PENALTY_PER_DAY;
    default:
      return cms::v1::LATE_POLICY_KIND_UNSPECIFIED;
  }
  return cms::v1::LATE_POLICY_KIND_UNSPECIFIED;
}

auto parse_scoring_mode(cms::v1::ScoringMode mode) -> ScoringMode {
  switch (mode) {
    case cms::v1::SCORING_MODE_BEST_SINGLE_SUBMISSION:
      return ScoringMode::best_single_submission;
    case cms::v1::SCORING_MODE_BINARY:
      return ScoringMode::binary;
    case cms::v1::SCORING_MODE_BEST_PER_SUBTASK:
    case cms::v1::SCORING_MODE_UNSPECIFIED:
    default:
      return ScoringMode::best_per_subtask;
  }
  return ScoringMode::best_per_subtask;
}

auto to_proto_scoring_mode(ScoringMode mode) -> cms::v1::ScoringMode {
  switch (mode) {
    case ScoringMode::best_per_subtask:
      return cms::v1::SCORING_MODE_BEST_PER_SUBTASK;
    case ScoringMode::best_single_submission:
      return cms::v1::SCORING_MODE_BEST_SINGLE_SUBMISSION;
    case ScoringMode::binary:
      return cms::v1::SCORING_MODE_BINARY;
    default:
      return cms::v1::SCORING_MODE_UNSPECIFIED;
  }
  return cms::v1::SCORING_MODE_UNSPECIFIED;
}

auto to_proto_run_status(SimilarityRunStatus status) -> cms::v1::SimilarityRunStatus {
  switch (status) {
    case SimilarityRunStatus::queued:
      return cms::v1::SIMILARITY_RUN_STATUS_QUEUED;
    case SimilarityRunStatus::running:
      return cms::v1::SIMILARITY_RUN_STATUS_RUNNING;
    case SimilarityRunStatus::completed:
      return cms::v1::SIMILARITY_RUN_STATUS_COMPLETED;
    case SimilarityRunStatus::failed:
      return cms::v1::SIMILARITY_RUN_STATUS_FAILED;
    default:
      return cms::v1::SIMILARITY_RUN_STATUS_UNSPECIFIED;
  }
  return cms::v1::SIMILARITY_RUN_STATUS_UNSPECIFIED;
}

auto parse_review_status(cms::v1::SimilarityReviewStatus status) -> Result<SimilarityReviewStatus> {
  switch (status) {
    case cms::v1::SIMILARITY_REVIEW_STATUS_CLEARED:
      return SimilarityReviewStatus::cleared;
    case cms::v1::SIMILARITY_REVIEW_STATUS_FLAGGED:
      return SimilarityReviewStatus::flagged;
    case cms::v1::SIMILARITY_REVIEW_STATUS_CONFIRMED:
      return SimilarityReviewStatus::confirmed;
    case cms::v1::SIMILARITY_REVIEW_STATUS_UNREVIEWED:
    case cms::v1::SIMILARITY_REVIEW_STATUS_UNSPECIFIED:
    default:
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "review decision cannot be unreviewed"));
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid review status"));
}

auto to_proto_review_status(SimilarityReviewStatus status) -> cms::v1::SimilarityReviewStatus {
  switch (status) {
    case SimilarityReviewStatus::unreviewed:
      return cms::v1::SIMILARITY_REVIEW_STATUS_UNREVIEWED;
    case SimilarityReviewStatus::cleared:
      return cms::v1::SIMILARITY_REVIEW_STATUS_CLEARED;
    case SimilarityReviewStatus::flagged:
      return cms::v1::SIMILARITY_REVIEW_STATUS_FLAGGED;
    case SimilarityReviewStatus::confirmed:
      return cms::v1::SIMILARITY_REVIEW_STATUS_CONFIRMED;
    default:
      return cms::v1::SIMILARITY_REVIEW_STATUS_UNSPECIFIED;
  }
  return cms::v1::SIMILARITY_REVIEW_STATUS_UNSPECIFIED;
}

auto parse_source_language(cms::v1::LanguageId language) -> Result<SourceLanguage> {
  switch (language) {
    case cms::v1::LANGUAGE_ID_C17:
      return SourceLanguage::c;
    case cms::v1::LANGUAGE_ID_CPP11:
    case cms::v1::LANGUAGE_ID_CPP14:
    case cms::v1::LANGUAGE_ID_CPP17:
    case cms::v1::LANGUAGE_ID_CPP20:
    case cms::v1::LANGUAGE_ID_CPP23:
      return SourceLanguage::cpp;
    case cms::v1::LANGUAGE_ID_PYTHON3_CPYTHON:
    case cms::v1::LANGUAGE_ID_PYTHON3_PYPY:
      return SourceLanguage::python;
    case cms::v1::LANGUAGE_ID_JAVA_LTS:
      return SourceLanguage::java;
    case cms::v1::LANGUAGE_ID_RUST:
      return SourceLanguage::rust;
    case cms::v1::LANGUAGE_ID_UNSPECIFIED:
    default:
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "invalid similarity language"));
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid similarity language"));
}

}  // namespace cms::classroom::grpc_util
