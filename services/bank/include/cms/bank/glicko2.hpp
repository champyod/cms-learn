#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::bank {

inline constexpr double GLICKO2_SCALE = 173.7178;
inline constexpr double GLICKO2_TAU = 0.5;
inline constexpr double GLICKO2_EPSILON = 0.000001;
inline constexpr int GLICKO2_MAX_ITERATIONS = 100;
inline constexpr double GLICKO2_DEFAULT_RATING = 1200.0;
inline constexpr double GLICKO2_MIN_RD = 30.0;
inline constexpr double GLICKO2_MAX_RD = 350.0;
inline constexpr double GLICKO2_DEFAULT_VOLATILITY = 0.06;
inline constexpr double GLICKO2_TASK_RD = 60.0;
inline constexpr double FLOW_MIN_PROBABILITY = 0.60;
inline constexpr double FLOW_MAX_PROBABILITY = 0.75;
inline constexpr double FLOW_TARGET_PROBABILITY = 0.675;

/// @brief Glicko-2 rating state matching `user_overall_ratings` / `user_topic_ratings`.
struct GlickoRating {
  double rating{GLICKO2_DEFAULT_RATING};
  double rating_deviation{GLICKO2_MAX_RD};
  double volatility{GLICKO2_DEFAULT_VOLATILITY};
  std::int32_t sample_count{0};
  std::string updated_at;
};

/// @brief One opponent or task outcome observed during a Glicko-2 rating period.
struct GlickoOutcome {
  double opponent_rating{GLICKO2_DEFAULT_RATING};
  double opponent_rd{GLICKO2_TASK_RD};
  double score{0.0};
};

/// @brief Per-topic Glicko-2 rating snapshot.
struct TopicMastery {
  std::string topic_id;
  GlickoRating rating;
};

/// @brief Overall and per-topic mastery profile for one principal.
struct MasteryProfile {
  GlickoRating overall;
  std::vector<TopicMastery> topics;
};

/// @brief Candidate task passed to the pure flow-zone ranking function.
struct FlowCandidate {
  std::string task_id;
  std::int32_t task_version{0};
  std::string title_en;
  std::string title_th;
  std::int32_t difficulty{0};
  std::vector<std::string> topic_ids;
  std::string task_kind;
  std::string ownership_mode;
  std::string status;
  std::string certification_outcome;
  std::int32_t points{0};
};

/// @brief Ranked recommendation entry with focus topic and predicted solve probability.
struct RecommendedTask {
  FlowCandidate task;
  std::string focus_topic_id;
  double predicted_solve_probability{0.0};
};

/// @brief Input for recording a judged submission outcome against overall and per-topic ratings.
struct RecordMasteryOutcomeInput {
  std::string idempotency_key;
  std::string caller_service;
  std::string principal_id;
  std::string task_id;
  std::int32_t task_version{0};
  double normalized_score{0.0};
};

/// @brief Result of updating overall and topic mastery ratings.
struct RecordMasteryOutcomeResult {
  GlickoRating updated_overall;
  std::vector<TopicMastery> updated_topics;
  bool replayed{false};
};

/// @brief Filters and bounds for recommending next practice tasks.
struct RecommendTasksRequest {
  std::string principal_id;
  std::string track_id;
  std::string stage_id;
  std::int32_t limit{10};
  double min_solve_probability{FLOW_MIN_PROBABILITY};
  double max_solve_probability{FLOW_MAX_PROBABILITY};
  std::vector<std::string> classroom_ids;
  std::vector<std::string> solved_task_ids;
};

/// @brief Validates that rating, RD (> 0), and volatility (> 0) are finite doubles.
/// @param rating Rating state to inspect.
/// @return Success or `invalid_argument`.
[[nodiscard]] auto validate_glicko_rating(const GlickoRating& rating) -> Result<void>;

/// @brief Applies Mark Glickman's Glicko-2 update over a batch of outcomes.
/// @param current Current rating state.
/// @param outcomes Outcomes in the rating period (empty inflates RD only).
/// @param tau System constant (default 0.5).
/// @return Updated rating with RD clamped to [30.0, 350.0], or `invalid_argument` on non-finite input.
[[nodiscard]] auto update_glicko2(const GlickoRating& current,
                                  std::span<const GlickoOutcome> outcomes,
                                  double tau = GLICKO2_TAU) -> Result<GlickoRating>;

/// @brief Computes Glicko-2 predicted solve probability E(player_r, task_difficulty, task_rd).
/// @param player_rating Player rating on the Glicko-2 scale.
/// @param task_difficulty Task difficulty on the same scale.
/// @param task_rd Task rating deviation (default 60.0).
/// @return Probability in (0, 1), or `invalid_argument` if any input is non-finite or RD <= 0.
[[nodiscard]] auto predict_solve_probability(double player_rating, double task_difficulty,
                                             double task_rd = GLICKO2_TASK_RD) -> Result<double>;

/// @brief Ranks candidate tasks by weakest focus topic and flow-zone solve probability band.
/// @param overall_rating User's overall rating.
/// @param topic_ratings User's known per-topic ratings (unseen topics default to 1200.0).
/// @param stage_topic_ids Optional stage topic filter (empty allows all candidate topics).
/// @param candidates Published visible candidate tasks.
/// @param solved_task_ids Task IDs to exclude.
/// @param min_prob Lower flow-zone probability bound.
/// @param max_prob Upper flow-zone probability bound.
/// @param limit Maximum recommendations returned.
/// @return Ranked recommendations or `invalid_argument` on invalid bounds/ratings.
[[nodiscard]] auto rank_flow_zone_candidates(const GlickoRating& overall_rating,
                                             std::span<const TopicMastery> topic_ratings,
                                             std::span<const std::string> stage_topic_ids,
                                             std::span<const FlowCandidate> candidates,
                                             std::span<const std::string> solved_task_ids,
                                             double min_prob, double max_prob,
                                             std::int32_t limit) -> Result<std::vector<RecommendedTask>>;

/// @brief Returns the mastery profile (overall + per-topic ratings) for @p principal_id.
/// @param actor Authenticated actor (self, admin, or service reading on behalf of a principal).
/// @param pool Bank database pool.
/// @param principal_id UUID text of the learner principal.
/// @return Loaded mastery profile (defaults to 1200 / 350 / 0.06 when unseen).
[[nodiscard]] auto get_mastery_profile(const cms::authz::ActorContext& actor, cms::db::PgPool& pool,
                                       std::string_view principal_id) -> Result<MasteryProfile>;

/// @brief Reports whether @p actor may read the mastery profile of @p principal_id.
[[nodiscard]] auto can_read_mastery(const cms::authz::ActorContext& actor,
                                    std::string_view principal_id) -> bool;

/// @brief Updates overall and every task topic's Glicko-2 rating atomically in one transaction.
/// @param actor Authenticated submission or judge service actor with content_write.
/// @param pool Bank database pool.
/// @param input Outcome payload including idempotency key and normalized score in [0, 1].
/// @return Updated overall and per-topic ratings.
[[nodiscard]] auto record_outcome_for_mastery(const cms::authz::ActorContext& actor,
                                              cms::db::PgPool& pool,
                                              const RecordMasteryOutcomeInput& input)
    -> Result<RecordMasteryOutcomeResult>;

/// @brief Erases mastery ratings for a closed account, serialized with mastery writes for the principal.
/// @param actor Authenticated service or admin actor holding user_write.
/// @param pool Bank database pool.
/// @param principal_id UUID text of the closed principal.
/// @return Success or validation/database error.
[[nodiscard]] auto handle_account_closed(const cms::authz::ActorContext& actor, cms::db::PgPool& pool,
                                         std::string_view principal_id) -> Result<void>;

/// @brief Queries visible published tasks matching stage filters and ranks them in the flow zone.
/// @param pool Bank database pool.
/// @param actor Authenticated actor context for visibility filtering.
/// @param request Recommendation filters and probability band.
/// @return Ranked recommendations or error.
[[nodiscard]] auto recommend_next_tasks(cms::db::PgPool& pool,
                                        const cms::authz::ActorContext& actor,
                                        const RecommendTasksRequest& request)
    -> Result<std::vector<RecommendedTask>>;

}  // namespace cms::bank
