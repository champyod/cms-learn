#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <google/protobuf/timestamp.pb.h>

#include <cms/authz/policy.hpp>
#include <cms/classroom/gradebook_timer.hpp>
#include <cms/classroom/lms_store.hpp>
#include <cms/classroom/similarity_engine.hpp>
#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/v1/classroom.pb.h>
#include <cms/v1/common.pb.h>

namespace cms::classroom::grpc_util {

/// @brief Converts a verified assertion call into the core actor context.
[[nodiscard]] auto actor_from_call(const rpc::VerifiedCall& call) -> Result<authz::ActorContext>;

/// @brief Converts epoch microseconds to a protobuf Timestamp.
[[nodiscard]] auto timestamp_from_us(std::int64_t epoch_us) -> google::protobuf::Timestamp;

/// @brief Converts a protobuf Timestamp to epoch microseconds when present and valid.
[[nodiscard]] auto optional_us_from_timestamp(const google::protobuf::Timestamp& timestamp,
                                               bool has_timestamp) -> Result<std::optional<std::int64_t>>;

/// @brief Converts a proto PageRequest into the library page request.
[[nodiscard]] auto page_request(const cms::v1::PageRequest& page) -> PageRequest;

/// @brief Fills a proto PageInfo from a library page info.
void fill_page_info(const PageInfo& source, cms::v1::PageInfo* target);

/// @brief Parses a proto role enumerator; UNSPECIFIED is rejected.
[[nodiscard]] auto parse_role(cms::v1::ClassroomRole role) -> Result<ClassroomRole>;

/// @brief Maps a stored role to its wire enumerator.
[[nodiscard]] auto to_proto_role(ClassroomRole role) -> cms::v1::ClassroomRole;

/// @brief Parses a proto late policy enumerator; UNSPECIFIED defaults to allow_full.
[[nodiscard]] auto parse_late_policy(cms::v1::LatePolicyKind policy) -> LatePolicy;

/// @brief Maps a stored late policy to its wire enumerator.
[[nodiscard]] auto to_proto_late_policy(LatePolicy policy) -> cms::v1::LatePolicyKind;

/// @brief Parses a proto scoring mode enumerator; UNSPECIFIED defaults to best_per_subtask.
[[nodiscard]] auto parse_scoring_mode(cms::v1::ScoringMode mode) -> ScoringMode;

/// @brief Maps a stored scoring mode to its wire enumerator.
[[nodiscard]] auto to_proto_scoring_mode(ScoringMode mode) -> cms::v1::ScoringMode;

/// @brief Maps a stored similarity run status to its wire enumerator.
[[nodiscard]] auto to_proto_run_status(SimilarityRunStatus status) -> cms::v1::SimilarityRunStatus;

/// @brief Parses a proto review status; UNSPECIFIED is rejected.
[[nodiscard]] auto parse_review_status(cms::v1::SimilarityReviewStatus status)
    -> Result<SimilarityReviewStatus>;

/// @brief Maps a stored review status to its wire enumerator.
[[nodiscard]] auto to_proto_review_status(SimilarityReviewStatus status)
    -> cms::v1::SimilarityReviewStatus;

/// @brief Maps a proto language enumerator to a similarity source language.
[[nodiscard]] auto parse_source_language(cms::v1::LanguageId language) -> Result<SourceLanguage>;

}  // namespace cms::classroom::grpc_util
