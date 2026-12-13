#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <cms/api/actor.hpp>
#include <cms/db/connection.hpp>
#include <cms/error.hpp>
#include <cms/token_similarity.hpp>

namespace cms::api {

/// @brief One measured pair, as the review screen reads it (ADR 0069).
struct ComparisonRow {
  std::string left_submission;
  std::string right_submission;
  std::int64_t token_window;
  std::int64_t shared;
  std::int64_t smaller;
};

/// @brief Records what a comparison measured between two submissions of one task version.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting — the job that measured the pair.
/// @param classroom_id The classroom the pair belongs to.
/// @param task_id The task both submissions answer.
/// @param task_version The version both submissions answer.
/// @param left_submission The first submission's id.
/// @param right_submission The second submission's id.
/// @param score The measurement; its window, shared and smaller counters are stored, not its ratio.
/// @return Nothing, or the refusal naming the capability the actor lacks in this classroom.
[[nodiscard]] Result<void> record_comparison(db::connection& database, const Actor& actor,
                                            std::string_view classroom_id, std::string_view task_id,
                                            std::int64_t task_version, std::string_view left_submission,
                                            std::string_view right_submission, const TokenSimilarity& score);

/// @brief The pairs measured for one task version in one classroom, as the classroom reads them.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param classroom_id The classroom to read.
/// @param task_id The task whose pairs are wanted.
/// @param task_version The version the pairs were measured at.
/// @return The rows, or the refusal naming the capability the actor lacks in this classroom.
[[nodiscard]] Result<std::vector<ComparisonRow>> comparisons_in(db::connection& database, const Actor& actor,
                                                               std::string_view classroom_id,
                                                               std::string_view task_id,
                                                               std::int64_t task_version);

}  // namespace cms::api
