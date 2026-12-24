#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::classroom {

inline constexpr std::size_t MAX_ROSTER_CSV_BYTES = 2U * 1024U * 1024U;
inline constexpr std::size_t MAX_ROSTER_ROWS = 5000;
inline constexpr std::size_t MAX_ROSTER_ROW_ERRORS = 100;
inline constexpr std::size_t MAX_CSV_FIELD_BYTES = 512;
inline constexpr std::size_t MAX_ANNOUNCEMENT_BODY_BYTES = 65536;
inline constexpr std::size_t MAX_TITLE_BYTES = 256;
inline constexpr std::size_t MAX_ACCOMMODATION_REASON_BYTES = 2000;
inline constexpr std::size_t MAX_ASSIGNMENTS_PER_CLASSROOM = 100;
inline constexpr std::int32_t DEFAULT_PAGE_SIZE = 50;
inline constexpr std::int32_t MAX_PAGE_SIZE = 200;
inline constexpr std::int32_t MIN_OLYMPIAD_WINDOW_SECONDS = 300;
inline constexpr std::int32_t MAX_OLYMPIAD_WINDOW_SECONDS = 86400;
inline constexpr std::int64_t MAX_EXTRA_TIME_SECONDS = 7 * 86400;
inline constexpr std::int64_t MICROS_PER_SECOND = 1'000'000;

enum class ClassroomRole : std::uint8_t { owner, teacher, learner };

enum class LatePolicy : std::uint8_t { disallow, allow_full, penalty_per_day };

enum class ScoringMode : std::uint8_t { best_per_subtask, best_single_submission, binary };

/// @brief Canonical database spelling of a role.
/// @param role Role enumerator.
/// @return `owner`, `teacher` or `learner`.
[[nodiscard]] auto role_to_string(ClassroomRole role) noexcept -> std::string_view;

/// @brief Fail-closed role parser.
/// @param text Database or wire spelling.
/// @return Parsed role or `invalid_argument`.
[[nodiscard]] auto parse_role(std::string_view text) -> Result<ClassroomRole>;

/// @brief Canonical database spelling of a late policy.
/// @param policy Policy enumerator.
/// @return `disallow`, `allow_full` or `penalty_per_day`.
[[nodiscard]] auto late_policy_to_string(LatePolicy policy) noexcept -> std::string_view;

/// @brief Fail-closed late policy parser.
/// @param text Database spelling.
/// @return Parsed policy or `invalid_argument`.
[[nodiscard]] auto parse_late_policy(std::string_view text) -> Result<LatePolicy>;

/// @brief Canonical database spelling of a scoring mode.
/// @param mode Scoring mode enumerator.
/// @return Database spelling.
[[nodiscard]] auto scoring_mode_to_string(ScoringMode mode) noexcept -> std::string_view;

/// @brief Fail-closed scoring mode parser.
/// @param text Database spelling.
/// @return Parsed mode or `invalid_argument`.
[[nodiscard]] auto parse_scoring_mode(std::string_view text) -> Result<ScoringMode>;

/// @brief Reports whether @p text is a canonical 36-character UUID.
/// @param text Candidate text.
/// @return True when it is lowercase or uppercase hexadecimal with hyphens in the right places.
[[nodiscard]] auto is_uuid_text(std::string_view text) noexcept -> bool;

/// @brief Generates a time-ordered UUIDv7 as lowercase text using libsodium randomness.
/// @return UUID text or `unavailable` when libsodium cannot initialise.
[[nodiscard]] auto new_uuid() -> Result<std::string>;

/// @brief Hashes a lock name into a signed 64-bit advisory lock key (FNV-1a).
/// @param name Stable lock name.
/// @return Key for `PgTransaction::acquire_advisory_xact_lock`.
[[nodiscard]] auto advisory_key(std::string_view name) noexcept -> std::int64_t;

/// @brief Parses a PostgreSQL integer column.
/// @param text Column text.
/// @return Value or `internal` when the column is malformed.
[[nodiscard]] auto parse_db_int64(std::string_view text) -> Result<std::int64_t>;

/// @brief Parses a PostgreSQL float8 column and rejects non-finite values.
/// @param text Column text.
/// @return Finite value or `internal`.
[[nodiscard]] auto parse_db_double(std::string_view text) -> Result<double>;

/// @brief Formats a finite double with the shortest round-trip spelling.
/// @param value Finite value.
/// @return Decimal text; non-finite input yields `0`.
[[nodiscard]] auto format_double(double value) -> std::string;

/// @brief Splits a PostgreSQL one-dimensional array of simple unquoted elements such as `{a,b}`.
/// @param text Array text.
/// @return Elements, empty for `{}`.
[[nodiscard]] auto parse_pg_array(std::string_view text) -> std::vector<std::string>;

/// @brief Joins already validated simple elements into a PostgreSQL array literal.
/// @param elements UUIDs or short lowercase names containing no braces, commas, quotes or whitespace.
/// @return Array literal text for a `$n::type[]` parameter.
[[nodiscard]] auto format_pg_array(std::span<const std::string> elements) -> std::string;

/// @brief Offset pagination request; `page_token` is the opaque token of a previous response.
struct PageRequest {
  std::int32_t page_size{DEFAULT_PAGE_SIZE};
  std::string page_token;
};

/// @brief Pagination cursor returned beside a page of rows.
struct PageInfo {
  std::string next_page_token;
  bool has_more{false};
};

/// @brief Validated pagination window: fetch `limit + 1` rows from `offset`.
struct PageWindow {
  std::int32_t limit{DEFAULT_PAGE_SIZE};
  std::int64_t offset{0};
};

/// @brief Validates a page request.
/// @param request Caller request; a non-positive size selects `DEFAULT_PAGE_SIZE`.
/// @return Window bounded by `MAX_PAGE_SIZE`, or `invalid_argument` for an oversize page or malformed token.
[[nodiscard]] auto resolve_page(const PageRequest& request) -> Result<PageWindow>;

/// @brief Builds the response cursor once `limit + 1` rows were fetched.
/// @param window Window used for the query.
/// @param fetched_rows Number of rows the query returned (at most `limit + 1`).
/// @return Cursor with `has_more` set when an extra row existed.
[[nodiscard]] auto make_page_info(const PageWindow& window, std::size_t fetched_rows) -> PageInfo;

/// @brief One parsed CSV record with its 1-based record number.
struct CsvRecord {
  std::size_t number{0};
  std::vector<std::string> fields;
};

/// @brief RFC 4180 parser accepting quoted fields, embedded commas, doubled quotes and CRLF or LF.
/// @param text Whole CSV document.
/// @param max_records Maximum number of non-blank records accepted.
/// @return Records, or `invalid_argument` on unterminated quotes, stray quotes, NUL bytes,
///         oversize fields or too many records.
[[nodiscard]] auto parse_csv(std::string_view text, std::size_t max_records)
    -> Result<std::vector<CsvRecord>>;

/// @brief Prefixes a single quote to cells a spreadsheet would evaluate as a formula.
/// @param cell Raw cell text.
/// @return Cell with `'` prepended when its first non-space character is `=`, `+`, `-`, `@`, tab or CR.
[[nodiscard]] auto neutralize_csv_cell(std::string_view cell) -> std::string;

/// @brief Neutralises a formula prefix and applies RFC 4180 quoting.
/// @param cell Raw cell text.
/// @return Cell text safe to place between commas.
[[nodiscard]] auto format_csv_cell(std::string_view cell) -> std::string;

/// @brief Formats one CSV row terminated by CRLF.
/// @param cells Raw cell texts.
/// @return Row text.
[[nodiscard]] auto format_csv_row(std::span<const std::string> cells) -> std::string;

/// @brief Strict allow-list HTML sanitiser for announcement bodies.
/// @param html Untrusted HTML fragment.
/// @return Fragment with script, style, iframe, object, embed, svg and similar elements removed with their
///         content, every attribute except a vetted `href` dropped (so no `on*=` and no `style=`), and
///         `javascript:` style URLs discarded.
[[nodiscard]] auto sanitize_html(std::string_view html) -> std::string;

/// @brief Renders a Markdown subset (headings, lists, emphasis, code, links) and sanitises the result.
/// @param markdown Untrusted announcement source.
/// @return Sanitised HTML fragment.
[[nodiscard]] auto render_announcement_html(std::string_view markdown) -> std::string;

/// @brief One valid roster row.
struct RosterRow {
  std::size_t record_number{0};
  std::string principal_id;
  ClassroomRole role{ClassroomRole::learner};
  std::string display_name;
  bool is_external{false};
};

/// @brief Result of validating a roster CSV before any database write.
struct ParsedRoster {
  std::vector<RosterRow> rows;
  std::vector<std::string> row_errors;
  std::int32_t processed_rows{0};
  bool has_errors{false};
};

/// @brief Parses and validates a roster CSV with header `principal_id[,role]`.
/// @param csv_bytes Raw upload.
/// @return Rows and per-row errors, or `invalid_argument` when the file exceeds 2 MiB or 5,000 data rows or
///         is structurally malformed.
[[nodiscard]] auto parse_roster_csv(std::string_view csv_bytes) -> Result<ParsedRoster>;

struct NewOrganization {
  std::string idempotency_key;
  std::string slug;
  std::string name;
  std::optional<std::string> oidc_domain;
};

struct NewClassroom {
  std::string idempotency_key;
  std::string organization_id;
  std::string slug;
  std::string title;
  std::string term_label;
  std::string description{};
  std::string content_locale{"en"};
};

struct ClassroomRecord {
  std::string classroom_id;
  std::string organization_id;
  std::string slug;
  std::string title;
  std::string term_label;
  std::int32_t member_count{0};
  std::optional<ClassroomRole> role{};
  std::string description;
  std::string content_locale{"en"};
};

struct ClassroomPage {
  std::vector<ClassroomRecord> classrooms;
  PageInfo page_info;
};

struct MemberRecord {
  std::string principal_id;
  std::string display_name;
  ClassroomRole role{ClassroomRole::learner};
  bool is_external{false};
};

struct MemberPage {
  std::vector<MemberRecord> members;
  PageInfo page_info;
};

struct MemberUpsertOutcome {
  bool created{false};
};

struct NewAnnouncement {
  std::string idempotency_key;
  std::string classroom_id;
  std::string title;
  std::string body_markdown;
  bool pinned{false};
  std::string body_html{};
};

struct AnnouncementRecord {
  std::string announcement_id;
  std::string author_principal_id;
  std::string title;
  std::string body_html;
  bool pinned{false};
  std::int64_t posted_at_us{0};
  std::string author_display_name;
};

struct AnnouncementPage {
  std::vector<AnnouncementRecord> announcements;
  PageInfo page_info;
};

struct NewAssignment {
  std::string idempotency_key;
  std::string classroom_id;
  std::string title;
  std::string task_id;
  std::int32_t task_version{1};
  ScoringMode scoring_mode{ScoringMode::best_per_subtask};
  std::optional<std::int64_t> open_at_us;
  std::optional<std::int64_t> due_at_us;
  LatePolicy late_policy{LatePolicy::allow_full};
  double late_penalty_percent_per_day{0.0};
  std::optional<std::int32_t> olympiad_window_seconds;
};

struct AssignmentRecord {
  std::string assignment_id;
  std::string classroom_id;
  std::string title;
  std::string task_id;
  std::int32_t task_version{1};
  ScoringMode scoring_mode{ScoringMode::best_per_subtask};
  std::optional<std::int64_t> open_at_us;
  std::optional<std::int64_t> due_at_us;
  LatePolicy late_policy{LatePolicy::allow_full};
  double late_penalty_percent_per_day{0.0};
  std::optional<std::int32_t> olympiad_window_seconds;
  std::string status;
  bool is_submitted{false};
  double score{0.0};
  double max_score{100.0};
  std::int64_t created_at_us{0};
};

struct AssignmentPage {
  std::vector<AssignmentRecord> assignments;
  PageInfo page_info;
};

struct SetAccommodation {
  std::string idempotency_key;
  std::string assignment_id;
  std::string principal_id;
  std::int64_t extra_time_seconds{0};
  std::optional<std::int64_t> extended_due_at_us;
  std::string reason;
};

struct AccommodationRecord {
  std::string accommodation_id;
  std::string assignment_id;
  std::string principal_id;
  std::int64_t extra_time_seconds{0};
  std::optional<std::int64_t> extended_due_at_us;
  std::string reason;
  std::string granted_by_principal_id;
};

struct RosterImportOutcome {
  std::int32_t processed_rows{0};
  std::int32_t added_count{0};
  std::int32_t updated_count{0};
  std::vector<std::string> row_errors;
  bool was_applied{false};
};

struct AccountErasureReport {
  std::int64_t accommodations_deleted{0};
  std::int64_t organization_memberships_deleted{0};
  std::int64_t memberships_deleted{0};
  std::int64_t timer_sessions_deleted{0};
  std::int64_t gradebook_entries_deleted{0};
  std::int64_t similarity_pairs_deleted{0};
  std::int64_t similarity_clusters_deleted{0};
};

/// @brief Classroom row resolved for an authorised manager.
struct ClassroomScope {
  std::string classroom_id;
  std::string organization_id;
};

/// @brief Resolves a classroom and proves the actor may manage it.
/// @param tx Active transaction.
/// @param actor Authenticated actor.
/// @param classroom_id Classroom UUID text.
/// @return Scope when the actor holds `classroom:manage`, passes the Scoped-ABAC policy and is an owner or
///         teacher of the classroom in the database; `not_found` or `permission_denied` otherwise.
[[nodiscard]] auto require_classroom_manager(db::PgTransaction& tx, const authz::ActorContext& actor,
                                             std::string_view classroom_id) -> Result<ClassroomScope>;

/// @brief Resolves a classroom and proves the actor may read it.
/// @param tx Active transaction.
/// @param actor Authenticated actor.
/// @param classroom_id Classroom UUID text.
/// @return Scope, or `not_found` / `permission_denied`.
[[nodiscard]] auto require_classroom_reader(db::PgTransaction& tx, const authz::ActorContext& actor,
                                            std::string_view classroom_id) -> Result<ClassroomScope>;

/// @brief Populates classroom membership lists on @p actor from cms_classroom rows.
/// @param tx Active transaction.
/// @param actor Authenticated actor whose principal_id is looked up.
/// @return Success or a database error.
[[nodiscard]] auto hydrate_actor_memberships(db::PgTransaction& tx, authz::ActorContext& actor)
    -> Result<void>;

/// @brief Outcome of claiming an idempotency key inside a transaction.
struct IdempotencyClaim {
  bool is_replay{false};
  std::string resource_id;
  std::string key;
  std::string rpc_name;
  std::string caller_service;
  std::string fingerprint;
};

/// @brief Serialises on the key, replays an earlier result, or reserves the key for this request.
/// @param tx Active transaction.
/// @param actor Caller identity scoping the key.
/// @param rpc_name RPC namespace.
/// @param idempotency_key Caller key; empty disables idempotency.
/// @param request_digest_input Canonical text of the request; its SHA-256 detects a key reused with a
///        different payload.
/// @return Claim; `conflict` when the key was used with a different payload.
[[nodiscard]] auto claim_idempotency(db::PgTransaction& tx, const authz::ActorContext& actor,
                                     std::string_view rpc_name, std::string_view idempotency_key,
                                     std::string_view request_digest_input) -> Result<IdempotencyClaim>;

/// @brief Records the resource produced by a claimed key.
/// @param tx Active transaction.
/// @param claim Claim returned by `claim_idempotency`.
/// @param resource_id UUID text of the created resource.
/// @return Success or a database error.
[[nodiscard]] auto finish_idempotency(db::PgTransaction& tx, const IdempotencyClaim& claim,
                                      std::string_view resource_id) -> Result<void>;

/// @brief Creates an organization.
/// @param tx Active transaction (caller commits).
/// @param actor Platform admin holding `classroom:manage`.
/// @param request Slug, name and optional OIDC domain.
/// @return Organization UUID.
[[nodiscard]] auto create_organization(db::PgTransaction& tx, const authz::ActorContext& actor,
                                       const NewOrganization& request) -> Result<std::string>;

/// @brief Creates a classroom and enrols the actor as its owner.
/// @param tx Active transaction (caller commits).
/// @param actor Organization admin holding `classroom:manage`.
/// @param request Classroom attributes.
/// @return Classroom UUID.
[[nodiscard]] auto create_classroom(db::PgTransaction& tx, const authz::ActorContext& actor,
                                    const NewClassroom& request) -> Result<std::string>;

/// @brief Reads a classroom with its member count.
/// @param tx Active transaction.
/// @param actor Authenticated actor passing the read policy.
/// @param classroom_id Classroom UUID text.
/// @return Classroom record.
[[nodiscard]] auto get_classroom(db::PgTransaction& tx, const authz::ActorContext& actor,
                                 std::string_view classroom_id) -> Result<ClassroomRecord>;

/// @brief Lists classrooms visible to @p actor, optionally filtered by organization.
/// @param tx Active transaction.
/// @param actor Authenticated actor holding classroom:read.
/// @param organization_id Optional organization UUID filter; empty lists all visible classrooms.
/// @param page Pagination request.
/// @return Classroom page with the actor's role per classroom.
[[nodiscard]] auto list_classrooms(db::PgTransaction& tx, const authz::ActorContext& actor,
                                   std::string_view organization_id, const PageRequest& page)
    -> Result<ClassroomPage>;

/// @brief Adds or re-roles a member; refuses to demote the last owner or to let a teacher change an owner.
/// @param tx Active transaction (caller commits).
/// @param actor Classroom manager; only an owner may grant `owner` or change an owner/teacher role.
/// @param classroom_id Classroom UUID text.
/// @param principal_id Member principal UUID text.
/// @param role New role.
[[nodiscard]] auto upsert_member(db::PgTransaction& tx, const authz::ActorContext& actor,
                                 std::string_view classroom_id, std::string_view principal_id,
                                 ClassroomRole role, std::string_view display_name = "",
                                 std::optional<bool> is_external = std::nullopt)
    -> Result<MemberUpsertOutcome>;

/// @brief Lists members of a classroom, ordered by role priority then display name.
/// @param tx Active transaction.
/// @param actor Reader of the classroom.
/// @param classroom_id Classroom UUID text.
/// @param page Pagination request.
/// @return One page of members.
[[nodiscard]] auto list_members(db::PgTransaction& tx, const authz::ActorContext& actor,
                                std::string_view classroom_id, const PageRequest& page)
    -> Result<MemberPage>;

/// @brief Imports a roster CSV atomically: any row error applies nothing.
/// @param tx Active transaction (caller commits; on error the caller must roll back).
/// @param actor Classroom manager.
/// @param classroom_id Classroom UUID text.
/// @param csv_bytes Raw CSV upload (at most 2 MiB and 5,000 rows).
/// @param dry_run When true nothing is written and counts describe what would change.
/// @return Counts and per-row errors.
[[nodiscard]] auto bulk_import_roster_csv(db::PgTransaction& tx, const authz::ActorContext& actor,
                                          std::string_view classroom_id, std::string_view csv_bytes,
                                          bool dry_run) -> Result<RosterImportOutcome>;

/// @brief Posts an announcement whose HTML is sanitised before storage.
/// @param tx Active transaction (caller commits).
/// @param actor Classroom manager.
/// @param request Title and Markdown body.
/// @return Announcement UUID.
[[nodiscard]] auto post_announcement(db::PgTransaction& tx, const authz::ActorContext& actor,
                                     const NewAnnouncement& request) -> Result<std::string>;

/// @brief Lists announcements, pinned first then newest first.
/// @param tx Active transaction.
/// @param actor Reader of the classroom.
/// @param classroom_id Classroom UUID text.
/// @param page Pagination request.
/// @return One page.
[[nodiscard]] auto list_announcements(db::PgTransaction& tx, const authz::ActorContext& actor,
                                      std::string_view classroom_id, const PageRequest& page)
    -> Result<AnnouncementPage>;

/// @brief Creates an assignment bound to a pinned task version.
/// @param tx Active transaction (caller commits).
/// @param actor Classroom manager.
/// @param request Assignment attributes; every persisted field is part of the idempotency digest.
/// @return Assignment UUID. Fails with `conflict` when the classroom already holds
///         `MAX_ASSIGNMENTS_PER_CLASSROOM` assignments.
[[nodiscard]] auto create_assignment(db::PgTransaction& tx, const authz::ActorContext& actor,
                                     const NewAssignment& request) -> Result<std::string>;

/// @brief Lists assignments ordered by creation.
/// @param tx Active transaction.
/// @param actor Reader of the classroom.
/// @param classroom_id Classroom UUID text.
/// @param page Pagination request.
/// @return One page.
[[nodiscard]] auto list_assignments(db::PgTransaction& tx, const authz::ActorContext& actor,
                                    std::string_view classroom_id, const PageRequest& page)
    -> Result<AssignmentPage>;

/// @brief Lists assignments enriched with lifecycle status and one learner's latest scores.
/// @param tx Active transaction.
/// @param actor Reader of the classroom.
/// @param classroom_id Classroom UUID text.
/// @param page Pagination request.
/// @param principal_id Optional learner principal UUID used to fill submission/score fields.
/// @return One page of enriched assignments.
[[nodiscard]] auto list_assignments_for_learner(db::PgTransaction& tx,
                                                const authz::ActorContext& actor,
                                                std::string_view classroom_id,
                                                const PageRequest& page,
                                                std::string_view principal_id)
    -> Result<AssignmentPage>;

/// @brief Reads one assignment without an authorisation check, for sibling modules that already authorised.
/// @param tx Active transaction.
/// @param assignment_id Assignment UUID text.
/// @return Record or `not_found`.
[[nodiscard]] auto load_assignment(db::PgTransaction& tx, std::string_view assignment_id)
    -> Result<AssignmentRecord>;

/// @brief Grants or updates a student accommodation and extends a running personal timer accordingly.
/// @param tx Active transaction (caller commits).
/// @param actor Classroom owner or teacher holding `classroom:manage`.
/// @param request Accommodation; `reason` is sensitive and never logged.
/// @return Accommodation UUID.
[[nodiscard]] auto set_student_accommodation(db::PgTransaction& tx, const authz::ActorContext& actor,
                                             const SetAccommodation& request) -> Result<std::string>;

/// @brief Reads a student accommodation.
/// @param tx Active transaction.
/// @param actor Classroom owner or teacher holding `classroom:manage`; nobody else may read `reason`.
/// @param assignment_id Assignment UUID text.
/// @param principal_id Student principal UUID text.
/// @return Record, or an empty optional when none exists.
[[nodiscard]] auto get_student_accommodation(db::PgTransaction& tx, const authz::ActorContext& actor,
                                             std::string_view assignment_id,
                                             std::string_view principal_id)
    -> Result<std::optional<AccommodationRecord>>;

/// @brief Erases every personal record for a closed account, in the caller's transaction.
/// @param tx Active transaction (caller commits).
/// @param actor Authenticated service or admin holding `user:write`.
/// @param principal_id Closed principal UUID text.
/// @return Per-table deletion counts. Similarity pairs and clusters that reference the principal are removed.
[[nodiscard]] auto handle_account_closed(db::PgTransaction& tx, const authz::ActorContext& actor,
                                         std::string_view principal_id)
    -> Result<AccountErasureReport>;

}  // namespace cms::classroom
