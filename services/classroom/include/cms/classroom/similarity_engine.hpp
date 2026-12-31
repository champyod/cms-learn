#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/classroom/lms_store.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

struct TSLanguage;

namespace cms::classroom {

inline constexpr std::int32_t MIN_WINNOW_PARAMETER = 5;
inline constexpr std::int32_t MAX_WINNOW_PARAMETER = 100;
inline constexpr std::int32_t DEFAULT_WINNOW_KGRAM = 25;
inline constexpr std::int32_t DEFAULT_WINNOW_WINDOW = 15;
inline constexpr std::size_t MAX_COHORT_SUBMISSIONS = 500;
inline constexpr std::size_t MAX_RUN_COHORT_SOURCES = 100;
inline constexpr std::size_t MAX_RUN_COHORT_SOURCE_BYTES = 32U * 1024U * 1024U;
inline constexpr std::chrono::milliseconds DEFAULT_SIMILARITY_RUN_DEADLINE{60000};
inline constexpr std::size_t MAX_ACTIVE_RUNS_PER_ORGANIZATION = 2;
inline constexpr std::size_t MAX_SOURCE_BYTES = 512U * 1024U;
inline constexpr std::size_t MAX_HIGHLIGHTS_PER_PAIR = 64;
inline constexpr std::size_t MAX_PAIRS_PER_RUN = 5000;
inline constexpr std::size_t MIN_CORPUS_FOR_IDF = 5;
inline constexpr std::int64_t STALE_RUN_SECONDS = 3600;
inline constexpr std::int64_t PARSE_TIMEOUT_MICROS = 2'000'000;

enum class SourceLanguage : std::uint8_t { c, cpp, python, java, rust };

enum class SimilarityRunStatus : std::uint8_t { queued, running, completed, failed };

enum class SimilarityReviewStatus : std::uint8_t { unreviewed, cleared, flagged, confirmed };

/// @brief Canonical short name stored in `similarity_runs.languages`.
/// @param language Language enumerator.
/// @return `c`, `cpp`, `python`, `java` or `rust`.
[[nodiscard]] auto language_to_string(SourceLanguage language) noexcept -> std::string_view;

/// @brief Parses a short name or a proto `LANGUAGE_ID_*` name into a language family.
/// @param text Short name or proto enumerator name.
/// @return Language or `invalid_argument`.
[[nodiscard]] auto parse_language(std::string_view text) -> Result<SourceLanguage>;

/// @brief Database spelling of a run status.
/// @param status Status enumerator.
/// @return `queued`, `running`, `completed` or `failed`.
[[nodiscard]] auto run_status_to_string(SimilarityRunStatus status) noexcept -> std::string_view;

/// @brief Fail-closed run status parser.
/// @param text Database spelling.
/// @return Status or `internal` for an unknown stored value.
[[nodiscard]] auto parse_run_status(std::string_view text) -> Result<SimilarityRunStatus>;

/// @brief Database spelling of a review status.
/// @param status Status enumerator.
/// @return `unreviewed`, `cleared`, `flagged` or `confirmed`.
[[nodiscard]] auto review_status_to_string(SimilarityReviewStatus status) noexcept -> std::string_view;

/// @brief Fail-closed review status parser.
/// @param text Database spelling.
/// @return Status or `invalid_argument`.
[[nodiscard]] auto parse_review_status(std::string_view text) -> Result<SimilarityReviewStatus>;

/// @brief Optional Tree-sitter grammars. C and C++ always use the linked `tree_sitter_c()` grammar unless
///        `c_family` overrides it; a non-null Python, Java or Rust grammar replaces that language's structural
///        lexer with a real AST walk.
struct GrammarRegistry {
  const TSLanguage* c_family{nullptr};
  const TSLanguage* python{nullptr};
  const TSLanguage* java{nullptr};
  const TSLanguage* rust{nullptr};
};

/// @brief One normalised token with the 1-based source line it started on.
struct Token {
  std::string text;
  std::int32_t line{1};
};

/// @brief Parses and normalises source into AST-shaped tokens.
/// @param language Source language family.
/// @param source Source text, at most `MAX_SOURCE_BYTES`.
/// @param grammars Optional grammar overrides.
/// @return Pre-order node kinds and leaves with identifiers as `ID`, numbers as `NUM`, strings and characters
///         as `STR`, and comments and whitespace removed.
[[nodiscard]] auto normalize_source(SourceLanguage language, std::string_view source,
                                    const GrammarRegistry& grammars = {}) -> Result<std::vector<Token>>;

/// @brief One selected winnowing fingerprint.
struct Fingerprint {
  std::uint64_t hash{0};
  std::int32_t position{0};
};

/// @brief Schleimer-Wilkerson-Aiken winnowing over a 64-bit rolling k-gram hash.
/// @param tokens Normalised tokens.
/// @param kgram Window of tokens hashed together, within `[5, 100]`.
/// @param window Number of consecutive k-gram hashes per selection window, within `[5, 100]`.
/// @return Rightmost-minimum fingerprints in position order, or `invalid_argument` for bad parameters.
[[nodiscard]] auto winnow(std::span<const Token> tokens, std::int32_t kgram, std::int32_t window)
    -> Result<std::vector<Fingerprint>>;

struct SubmissionSource {
  std::string submission_id;
  std::string principal_id;
  SourceLanguage language{SourceLanguage::cpp};
  std::string source;
};

struct StarterTemplate {
  SourceLanguage language{SourceLanguage::cpp};
  std::string source;
};

struct AnalysisOptions {
  std::int32_t kgram{DEFAULT_WINNOW_KGRAM};
  std::int32_t window{DEFAULT_WINNOW_WINDOW};
  double min_score_threshold{0.5};
  double boilerplate_df_ratio{0.60};
  GrammarRegistry grammars;
};

struct LineHighlight {
  std::int32_t left_start_line{0};
  std::int32_t left_end_line{0};
  std::int32_t right_start_line{0};
  std::int32_t right_end_line{0};
};

struct PairResult {
  std::string left_submission_id;
  std::string right_submission_id;
  std::string left_principal_id;
  std::string right_principal_id;
  double similarity_score{0.0};
  double idf_filtered_overlap{0.0};
  std::vector<LineHighlight> highlights;
  std::optional<std::size_t> cluster_index;
};

struct ClusterResult {
  std::vector<std::string> principal_ids;
  double max_pair_score{0.0};
};

struct SimilarityAnalysis {
  std::vector<PairResult> pairs;
  std::vector<ClusterResult> clusters;
  std::size_t qualifying_pair_count{0};
};

/// @brief Compares a cohort with winnowing, corpus IDF boilerplate filtering and union-find clustering.
/// @param sources Submissions of one cohort (at most `MAX_COHORT_SUBMISSIONS`), unique ids.
/// @param templates Starter templates whose fingerprints never count as similarity.
/// @param options Winnowing parameters, threshold and grammar overrides.
/// @return Pairs scoring at least the threshold (canonical `left_submission_id < right_submission_id`, best
///         first, at most `MAX_PAIRS_PER_RUN`) and collusion clusters of principals.
///
/// `similarity_score` is the containment of the smaller boilerplate-free fingerprint set in the larger one.
/// `idf_filtered_overlap` is the share of the raw shared fingerprints that survive the boilerplate filter.
/// A hash is boilerplate when it occurs in a starter template, or when the cohort holds at least
/// `MIN_CORPUS_FOR_IDF` submissions and its document frequency ratio exceeds `boilerplate_df_ratio`.
[[nodiscard]] auto analyze_similarity(std::span<const SubmissionSource> sources,
                                      std::span<const StarterTemplate> templates,
                                      const AnalysisOptions& options) -> Result<SimilarityAnalysis>;

struct SimilarityRunRequest {
  std::string idempotency_key;
  std::string classroom_id;
  std::string assignment_id;
  std::vector<SourceLanguage> languages;
  double min_score_threshold{0.5};
  std::optional<std::int32_t> winnow_kgram;
  std::optional<std::int32_t> winnow_window;
};

struct SimilarityRunTicket {
  std::string run_id;
  SimilarityRunStatus status{SimilarityRunStatus::queued};
};

/// @brief Queues a similarity run.
/// @param tx Active transaction (caller commits).
/// @param actor Classroom manager holding `classroom:manage`.
/// @param request Run parameters; winnowing parameters default to 25 and 15.
/// @return Ticket in `queued` state. Fails with `conflict` when the organization already has
///         `MAX_ACTIVE_RUNS_PER_ORGANIZATION` queued or running runs; runs older than `STALE_RUN_SECONDS` are
///         failed first so a crashed worker cannot hold a slot forever.
[[nodiscard]] auto trigger_similarity_run(db::PgTransaction& tx, const authz::ActorContext& actor,
                                          const SimilarityRunRequest& request)
    -> Result<SimilarityRunTicket>;

struct SimilarityRunSummary {
  std::int32_t pair_count{0};
  std::int32_t cluster_count{0};
  std::int32_t corpus_size{0};
};

/// @brief Executes a queued run: claims it, analyses off-transaction, then persists and enqueues the event.
/// @param pool Connection pool; each phase borrows and releases one connection.
/// @param actor Service actor holding `similarity:review`.
/// @param run_id Run UUID text in `queued` state.
/// @param sources Cohort submissions supplied by the submission service (at most
///        `MAX_RUN_COHORT_SOURCES` and `MAX_RUN_COHORT_SOURCE_BYTES` in total). Each source's
///        `source` text is released after tokenization to bound peak memory.
/// @param templates Starter templates for the assignment.
/// @param grammars Optional grammar overrides.
/// @return Counts. A cohort over either cap fails the run and returns `invalid_argument` naming the
///         limit. Pairs, clusters, the `completed` status and one
///         `cms.domain.classroom.similarity_completed` outbox row commit together.
[[nodiscard]] auto execute_similarity_run(db::PgPool& pool, const authz::ActorContext& actor,
                                          std::string_view run_id,
                                          std::span<SubmissionSource> sources,
                                          std::span<const StarterTemplate> templates,
                                          const GrammarRegistry& grammars = {})
    -> Result<SimilarityRunSummary>;

/// @brief Executes a queued run bounded by an absolute deadline.
/// @param pool Connection pool; each phase borrows and releases one connection.
/// @param actor Service actor holding `similarity:review`.
/// @param run_id Run UUID text in `queued` state.
/// @param sources Cohort submissions within the caps; each source's `source` text is released
///        after tokenization.
/// @param templates Starter templates for the assignment.
/// @param deadline Absolute steady-clock instant after which the run fails with
///        `unavailable` naming the deadline, checked between sources and comparison steps.
/// @param grammars Optional grammar overrides.
/// @return Counts, or the first cap/deadline/analysis error after marking the run failed.
[[nodiscard]] auto execute_similarity_run_within(
    db::PgPool& pool, const authz::ActorContext& actor, std::string_view run_id,
    std::span<SubmissionSource> sources, std::span<const StarterTemplate> templates,
    std::chrono::steady_clock::time_point deadline, const GrammarRegistry& grammars = {})
    -> Result<SimilarityRunSummary>;

struct StoredPair {
  std::string pair_id;
  std::string left_submission_id;
  std::string right_submission_id;
  std::string left_principal_id;
  std::string right_principal_id;
  double similarity_score{0.0};
  double idf_filtered_overlap{0.0};
  SimilarityReviewStatus review_status{SimilarityReviewStatus::unreviewed};
  std::vector<LineHighlight> highlights;
};

struct StoredCluster {
  std::string cluster_id;
  std::vector<std::string> principal_ids;
  double max_pair_score{0.0};
};

struct SimilarityRunView {
  std::string run_id;
  std::string classroom_id;
  std::string assignment_id;
  SimilarityRunStatus status{SimilarityRunStatus::queued};
  std::int32_t corpus_size{0};
  std::vector<StoredPair> pairs;
  std::vector<StoredCluster> clusters;
  PageInfo page_info;
};

/// @brief Reads a run with one page of pairs (best score first) and all of its clusters.
/// @param tx Active transaction.
/// @param actor Reviewer holding `similarity:review` with read access to the classroom.
/// @param run_id Run UUID text.
/// @param page Pagination request over pairs.
/// @return Run view.
[[nodiscard]] auto get_similarity_run(db::PgTransaction& tx, const authz::ActorContext& actor,
                                      std::string_view run_id, const PageRequest& page)
    -> Result<SimilarityRunView>;

struct SimilarityRunListItem {
  std::string run_id;
  std::string classroom_id;
  std::string assignment_id;
  SimilarityRunStatus status{SimilarityRunStatus::queued};
  std::int32_t corpus_size{0};
  std::int32_t pair_count{0};
  std::int32_t cluster_count{0};
  std::optional<std::int64_t> created_at_us;
  std::optional<std::int64_t> completed_at_us;
};

struct SimilarityRunListPage {
  std::vector<SimilarityRunListItem> runs;
  PageInfo page_info;
};

/// @brief Lists similarity runs for a classroom, newest first.
/// @param tx Active transaction.
/// @param actor Reviewer holding `similarity:review`.
/// @param classroom_id Classroom UUID text.
/// @param assignment_id Optional assignment UUID filter; empty lists all assignments.
/// @param page Pagination request.
/// @return One page of run summaries.
[[nodiscard]] auto list_similarity_runs(db::PgTransaction& tx, const authz::ActorContext& actor,
                                        std::string_view classroom_id,
                                        std::string_view assignment_id, const PageRequest& page)
    -> Result<SimilarityRunListPage>;

/// @brief Marks a queued or running run failed so a source-fetch failure does not wedge slots.
/// @param tx Active transaction.
/// @param run_id Run UUID text.
/// @return Success or a database error.
[[nodiscard]] auto mark_similarity_run_failed(db::PgTransaction& tx, std::string_view run_id)
    -> Result<void>;

/// @brief Records a reviewer decision on one pair.
/// @param tx Active transaction (caller commits).
/// @param actor Reviewer holding `similarity:review` with read access to the classroom.
/// @param pair_id Pair UUID text.
/// @param status `cleared`, `flagged` or `confirmed`.
/// @param note Reviewer note of at most 2,000 bytes.
/// @return Success or `not_found` / `permission_denied` / `invalid_argument`.
[[nodiscard]] auto record_similarity_review_decision(db::PgTransaction& tx,
                                                     const authz::ActorContext& actor,
                                                     std::string_view pair_id,
                                                     SimilarityReviewStatus status,
                                                     std::string_view note) -> Result<void>;

/// @brief Encodes `cms.v1.SimilarityRunCompletedEvent` in protobuf wire format.
/// @param run_id Run UUID text.
/// @param classroom_id Classroom UUID text.
/// @param assignment_id Assignment UUID text.
/// @param pair_count Persisted pair count.
/// @param cluster_count Persisted cluster count.
/// @param completed_at_seconds Completion time, epoch seconds.
/// @param completed_at_nanos Completion time, nanoseconds part.
/// @return Serialized message bytes.
[[nodiscard]] auto encode_similarity_completed_event(std::string_view run_id,
                                                     std::string_view classroom_id,
                                                     std::string_view assignment_id,
                                                     std::int32_t pair_count,
                                                     std::int32_t cluster_count,
                                                     std::int64_t completed_at_seconds,
                                                     std::int32_t completed_at_nanos)
    -> std::vector<std::byte>;

}  // namespace cms::classroom
