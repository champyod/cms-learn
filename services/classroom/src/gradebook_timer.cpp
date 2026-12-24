#include <cms/classroom/gradebook_timer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cms::classroom {
namespace {

auto is_self_or_manager(db::PgTransaction& tx, const authz::ActorContext& actor,
                        std::string_view classroom_id, std::string_view principal_id)
    -> Result<void> {
  if (actor.kind == authz::ActorKind::unspecified || actor.principal_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "missing actor identity"));
  }
  if (!is_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (actor.principal_id == principal_id) {
    auto reader = require_classroom_reader(tx, actor, classroom_id);
    if (!reader.has_value()) {
      return std::unexpected(reader.error());
    }
    return {};
  }
  auto manager = require_classroom_manager(tx, actor, classroom_id);
  if (!manager.has_value()) {
    return std::unexpected(manager.error());
  }
  return {};
}

auto authorize_grade_writer(db::PgTransaction& tx, const authz::ActorContext& actor,
                            std::string_view classroom_id) -> Result<void> {
  if (actor.kind == authz::ActorKind::service &&
      actor.effective_caps.has(authz::Capability::submission_grade)) {
    return {};
  }
  auto manager = require_classroom_manager(tx, actor, classroom_id);
  if (!manager.has_value()) {
    return std::unexpected(manager.error());
  }
  return {};
}

auto load_server_now_us(db::PgTransaction& tx) -> Result<std::int64_t> {
  auto res =
      tx.exec_params("SELECT trunc(extract(epoch from now()) * 1000000)::bigint::text", {});
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return parse_db_int64(res->text(0, 0));
}

auto load_timer_row(db::PgTransaction& tx, std::string_view timer_id) -> Result<OlympiadTimer> {
  const std::array<db::PgParam, 1> params{db::PgParam::text(timer_id)};
  auto res = tx.exec_params(
      "SELECT id::text,"
      "       trunc(extract(epoch from started_at) * 1000000)::bigint::text,"
      "       trunc(extract(epoch from ends_at) * 1000000)::bigint::text,"
      "       trunc(extract(epoch from now()) * 1000000)::bigint::text"
      "  FROM olympiad_timer_sessions"
      " WHERE id = $1::uuid",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "olympiad timer not found"));
  }
  auto started = parse_db_int64(res->text(0, 1));
  auto ends = parse_db_int64(res->text(0, 2));
  auto now_us = parse_db_int64(res->text(0, 3));
  if (!started.has_value() || !ends.has_value() || !now_us.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed timer timestamp"));
  }
  OlympiadTimer out;
  out.timer_session_id = std::string{res->text(0, 0)};
  out.started_at_us = *started;
  out.ends_at_us = *ends;
  out.is_active = *now_us < *ends;
  out.remaining_seconds = out.is_active ? ((*ends - *now_us + MICROS_PER_SECOND - 1) / MICROS_PER_SECOND) : 0;
  return out;
}

auto load_accommodation_timing(db::PgTransaction& tx, std::string_view assignment_id,
                               std::string_view principal_id)
    -> Result<std::pair<std::int64_t, std::optional<std::int64_t>>> {
  const std::array<db::PgParam, 2> params{
      db::PgParam::text(assignment_id),
      db::PgParam::text(principal_id),
  };
  auto res = tx.exec_params(
      "SELECT extra_time_seconds::text,"
      "       CASE WHEN extended_due_at IS NULL THEN NULL ELSE trunc(extract(epoch from extended_due_at) * 1000000)::bigint::text END"
      "  FROM student_accommodations"
      " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::pair<std::int64_t, std::optional<std::int64_t>>{0, std::nullopt};
  }
  auto extra = parse_db_int64(res->text(0, 0));
  if (!extra.has_value()) {
    return std::unexpected(extra.error());
  }
  std::optional<std::int64_t> extended;
  if (!res->is_null(0, 1)) {
    auto parsed = parse_db_int64(res->text(0, 1));
    if (!parsed.has_value()) {
      return std::unexpected(parsed.error());
    }
    extended = *parsed;
  }
  return std::pair<std::int64_t, std::optional<std::int64_t>>{*extra, extended};
}

auto load_all_assignments(db::PgTransaction& tx, std::string_view classroom_id)
    -> Result<std::vector<AssignmentRecord>> {
  const std::array<db::PgParam, 1> params{db::PgParam::text(classroom_id)};
  auto res = tx.exec_params(
      "SELECT id::text, classroom_id::text, title, task_id, task_version::text, scoring_mode,"
      "       CASE WHEN open_at IS NULL THEN NULL ELSE trunc(extract(epoch from open_at) * 1000000)::bigint::text END,"
      "       CASE WHEN due_at IS NULL THEN NULL ELSE trunc(extract(epoch from due_at) * 1000000)::bigint::text END,"
      "       late_policy, late_penalty_percent_per_day::text, olympiad_window_seconds::text,"
      "       max_score::text, trunc(extract(epoch from created_at) * 1000000)::bigint::text"
      "  FROM assignments"
      " WHERE classroom_id = $1::uuid"
      " ORDER BY created_at ASC, id ASC",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  std::vector<AssignmentRecord> out;
  out.reserve(static_cast<std::size_t>(res->row_count()));
  for (int row = 0; row < res->row_count(); ++row) {
    AssignmentRecord item;
    item.assignment_id = std::string{res->text(row, 0)};
    item.classroom_id = std::string{res->text(row, 1)};
    item.title = std::string{res->text(row, 2)};
    item.task_id = std::string{res->text(row, 3)};
    auto ver = parse_db_int64(res->text(row, 4));
    auto mode = parse_scoring_mode(res->text(row, 5));
    auto policy = parse_late_policy(res->text(row, 8));
    auto penalty = parse_db_double(res->text(row, 9));
    if (!ver.has_value() || !mode.has_value() || !policy.has_value() || !penalty.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed assignment column"));
    }
    item.task_version = static_cast<std::int32_t>(*ver);
    item.scoring_mode = *mode;
    item.late_policy = *policy;
    item.late_penalty_percent_per_day = *penalty;
    if (!res->is_null(row, 6)) {
      auto open_us = parse_db_int64(res->text(row, 6));
      if (!open_us.has_value()) {
        return std::unexpected(open_us.error());
      }
      item.open_at_us = *open_us;
    }
    if (!res->is_null(row, 7)) {
      auto due_us = parse_db_int64(res->text(row, 7));
      if (!due_us.has_value()) {
        return std::unexpected(due_us.error());
      }
      item.due_at_us = *due_us;
    }
    if (!res->is_null(row, 10)) {
      auto win = parse_db_int64(res->text(row, 10));
      if (!win.has_value()) {
        return std::unexpected(win.error());
      }
      item.olympiad_window_seconds = static_cast<std::int32_t>(*win);
    }
    auto max_score = parse_db_double(res->text(row, 11));
    auto created = parse_db_int64(res->text(row, 12));
    if (!max_score.has_value() || !created.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed assignment score column"));
    }
    item.max_score = *max_score;
    item.created_at_us = *created;
    out.push_back(std::move(item));
  }
  return out;
}

auto fetch_gradebook_page_internal(db::PgTransaction& tx, std::string_view classroom_id,
                                   const std::vector<AssignmentRecord>& assignments,
                                   const PageWindow& window, std::string_view after_principal_id)
    -> Result<GradebookPage> {
  const std::array<db::PgParam, 3> member_params{
      db::PgParam::text(classroom_id),
      db::PgParam::int64(static_cast<std::int64_t>(window.limit) + 1),
      after_principal_id.empty() ? db::PgParam::null() : db::PgParam::text(after_principal_id),
  };
  auto members = tx.exec_params(
      "SELECT principal_id::text, display_name"
      "  FROM classroom_members"
      " WHERE classroom_id = $1::uuid AND role = 'learner'"
      "   AND ($3::text IS NULL OR principal_id > $3::text::uuid)"
      " ORDER BY principal_id ASC"
      " LIMIT $2::bigint",
      member_params);
  if (!members.has_value()) {
    return std::unexpected(members.error());
  }
  const std::size_t fetched = static_cast<std::size_t>(members->row_count());
  const std::size_t keep = std::min(fetched, static_cast<std::size_t>(window.limit));

  GradebookPage page;
  page.assignments = assignments;
  page.page_info = make_page_info(window, fetched);
  if (keep == 0) {
    return page;
  }

  std::vector<std::string> principal_ids;
  principal_ids.reserve(keep);
  std::unordered_map<std::string, std::size_t> row_index;
  page.rows.reserve(keep);
  for (std::size_t i = 0; i < keep; ++i) {
    std::string pid{members->text(static_cast<int>(i), 0)};
    row_index.emplace(pid, i);
    GradebookRow row;
    row.principal_id = pid;
    row.display_name = std::string{members->text(static_cast<int>(i), 1)};
    if (row.display_name.empty()) {
      row.display_name = pid;
    }
    row.cells.reserve(assignments.size());
    for (const auto& assignment : assignments) {
      GradebookCell cell;
      cell.assignment_id = assignment.assignment_id;
      cell.max_score = assignment.max_score;
      row.cells.push_back(std::move(cell));
    }
    page.rows.push_back(std::move(row));
    principal_ids.push_back(std::move(pid));
  }

  if (assignments.empty()) {
    return page;
  }

  std::unordered_map<std::string, std::size_t> assignment_index;
  for (std::size_t i = 0; i < assignments.size(); ++i) {
    assignment_index.emplace(assignments[i].assignment_id, i);
  }

  const std::array<db::PgParam, 2> entry_params{
      db::PgParam::text(classroom_id),
      db::PgParam::text(format_pg_array(principal_ids)),
  };
  auto entries = tx.exec_params(
      "SELECT g.assignment_id::text, g.principal_id::text,"
      "       g.in_window_score::text, g.upsolve_score::text, g.final_score::text, g.late::text"
      "  FROM gradebook_entries g"
      "  JOIN assignments a ON a.id = g.assignment_id"
      " WHERE a.classroom_id = $1::uuid"
      "   AND g.principal_id = ANY($2::uuid[])",
      entry_params);
  if (!entries.has_value()) {
    return std::unexpected(entries.error());
  }
  for (int i = 0; i < entries->row_count(); ++i) {
    const auto a_it = assignment_index.find(std::string{entries->text(i, 0)});
    const auto r_it = row_index.find(std::string{entries->text(i, 1)});
    if (a_it == assignment_index.end() || r_it == row_index.end()) {
      continue;
    }
    auto in_window = parse_db_double(entries->text(i, 2));
    auto upsolve = parse_db_double(entries->text(i, 3));
    auto final_score = parse_db_double(entries->text(i, 4));
    if (!in_window.has_value() || !upsolve.has_value() || !final_score.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed gradebook score"));
    }
    auto& cell = page.rows[r_it->second].cells[a_it->second];
    cell.in_window_score = *in_window;
    cell.upsolve_score = *upsolve;
    cell.final_score = *final_score;
    cell.is_late = entries->text(i, 5) == "true" || entries->text(i, 5) == "t";
  }
  return page;
}

}  // namespace

auto start_olympiad_timer(db::PgTransaction& tx, const authz::ActorContext& actor,
                          const StartOlympiadTimer& request) -> Result<OlympiadTimer> {
  auto assignment = load_assignment(tx, request.assignment_id);
  if (!assignment.has_value()) {
    return std::unexpected(assignment.error());
  }
  auto allowed = is_self_or_manager(tx, actor, assignment->classroom_id, request.principal_id);
  if (!allowed.has_value()) {
    return std::unexpected(allowed.error());
  }
  if (!assignment->olympiad_window_seconds.has_value()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assignment has no olympiad_window_seconds"));
  }
  auto account_lock = tx.acquire_advisory_xact_lock(
      advisory_key("account_closed:" + request.principal_id));
  if (!account_lock.has_value()) {
    return std::unexpected(account_lock.error());
  }
  const std::string digest_input = assignment->assignment_id + "\n" + request.principal_id;
  auto claim =
      claim_idempotency(tx, actor, "StartOlympiadTimer", request.idempotency_key, digest_input);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    return load_timer_row(tx, claim->resource_id);
  }
  auto now_us = load_server_now_us(tx);
  if (!now_us.has_value()) {
    return std::unexpected(now_us.error());
  }
  if (assignment->open_at_us.has_value() && *now_us < *assignment->open_at_us) {
    return std::unexpected(Error::make(ErrorCode::conflict, "assignment is not yet open"));
  }
  auto grade_lock = tx.acquire_advisory_xact_lock(
      advisory_key("grade:" + assignment->assignment_id + ":" + request.principal_id));
  if (!grade_lock.has_value()) {
    return std::unexpected(grade_lock.error());
  }
  auto timing = load_accommodation_timing(tx, assignment->assignment_id, request.principal_id);
  if (!timing.has_value()) {
    return std::unexpected(timing.error());
  }
  std::optional<std::int64_t> effective_due = assignment->due_at_us;
  if (timing->second.has_value() &&
      (!effective_due.has_value() || *timing->second > *effective_due)) {
    effective_due = timing->second;
  }
  if (effective_due.has_value() && *now_us >= *effective_due) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "assignment window has already closed"));
  }
  const std::int64_t total_seconds =
      static_cast<std::int64_t>(*assignment->olympiad_window_seconds) + timing->first;
  auto id = new_uuid();
  if (!id.has_value()) {
    return std::unexpected(id.error());
  }
  const std::array<db::PgParam, 4> params{
      db::PgParam::text(*id),
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(request.principal_id),
      db::PgParam::int64(total_seconds),
  };
  const std::array<db::PgParam, 2> key_params{
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(request.principal_id),
  };
  auto existing = tx.exec_params(
      "SELECT 1"
      "  FROM olympiad_timer_sessions"
      " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid",
      key_params);
  if (!existing.has_value()) {
    return std::unexpected(existing.error());
  }
  if (existing->row_count() > 0) {
    return std::unexpected(Error::make(ErrorCode::conflict, "olympiad timer already started"));
  }
  auto res = tx.exec_params(
      "INSERT INTO olympiad_timer_sessions (id, assignment_id, principal_id, started_at, ends_at)"
      " VALUES ($1::uuid, $2::uuid, $3::uuid, now(), now() + make_interval(secs => $4::bigint))"
      " RETURNING id::text,"
      "           trunc(extract(epoch from started_at) * 1000000)::bigint::text,"
      "           trunc(extract(epoch from ends_at) * 1000000)::bigint::text",
      params);
  if (!res.has_value()) {
    if (res.error().code == ErrorCode::conflict) {
      return std::unexpected(Error::make(ErrorCode::conflict, "olympiad timer already started"));
    }
    return std::unexpected(res.error());
  }
  auto started = parse_db_int64(res->text(0, 1));
  auto ends = parse_db_int64(res->text(0, 2));
  if (!started.has_value() || !ends.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed timer timestamp"));
  }
  auto finished = finish_idempotency(tx, *claim, *id);
  if (!finished.has_value()) {
    return std::unexpected(finished.error());
  }
  OlympiadTimer timer;
  timer.timer_session_id = std::string{res->text(0, 0)};
  timer.started_at_us = *started;
  timer.ends_at_us = *ends;
  timer.is_active = *ends > *started;
  timer.remaining_seconds = total_seconds;
  return timer;
}

auto get_olympiad_timer(db::PgTransaction& tx, const authz::ActorContext& actor,
                        std::string_view assignment_id, std::string_view principal_id)
    -> Result<OlympiadTimer> {
  auto assignment = load_assignment(tx, assignment_id);
  if (!assignment.has_value()) {
    return std::unexpected(assignment.error());
  }
  auto allowed = is_self_or_manager(tx, actor, assignment->classroom_id, principal_id);
  if (!allowed.has_value()) {
    return std::unexpected(allowed.error());
  }
  const std::array<db::PgParam, 2> params{
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(principal_id),
  };
  auto res = tx.exec_params(
      "SELECT id::text,"
      "       trunc(extract(epoch from started_at) * 1000000)::bigint::text,"
      "       trunc(extract(epoch from ends_at) * 1000000)::bigint::text,"
      "       trunc(extract(epoch from now()) * 1000000)::bigint::text"
      "  FROM olympiad_timer_sessions"
      " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "olympiad timer not found"));
  }
  auto started = parse_db_int64(res->text(0, 1));
  auto ends = parse_db_int64(res->text(0, 2));
  auto now_us = parse_db_int64(res->text(0, 3));
  if (!started.has_value() || !ends.has_value() || !now_us.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed timer timestamp"));
  }
  OlympiadTimer out;
  out.timer_session_id = std::string{res->text(0, 0)};
  out.started_at_us = *started;
  out.ends_at_us = *ends;
  out.is_active = *now_us < *ends;
  out.remaining_seconds = out.is_active ? ((*ends - *now_us + MICROS_PER_SECOND - 1) / MICROS_PER_SECOND) : 0;
  return out;
}

auto effective_deadline_us(const SubmissionPolicy& policy) -> std::optional<std::int64_t> {
  if (policy.timer_ends_at_us.has_value()) {
    return policy.timer_ends_at_us;
  }
  std::optional<std::int64_t> deadline = policy.due_at_us;
  if (policy.extended_due_at_us.has_value() &&
      (!deadline.has_value() || *policy.extended_due_at_us > *deadline)) {
    deadline = policy.extended_due_at_us;
  }
  return deadline;
}

auto evaluate_submission(const SubmissionPolicy& policy, std::int64_t submitted_at_us,
                         double raw_score) -> Result<SubmissionDecision> {
  if (!std::isfinite(raw_score) || raw_score < 0.0 || raw_score > MAX_RAW_SCORE) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "raw_score out of range"));
  }
  const double penalty_rate = std::isfinite(policy.penalty_percent_per_day)
                                  ? std::clamp(policy.penalty_percent_per_day, 0.0, 100.0)
                                  : 0.0;
  if (policy.open_at_us.has_value() && submitted_at_us < *policy.open_at_us) {
    return std::unexpected(Error::make(ErrorCode::conflict, "assignment is not yet open"));
  }
  if (policy.has_olympiad_window && !policy.timer_ends_at_us.has_value()) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "olympiad timer has not been started"));
  }
  const auto deadline = effective_deadline_us(policy);
  SubmissionDecision decision;
  if (!deadline.has_value() || submitted_at_us <= *deadline) {
    decision.phase = SubmissionPhase::in_window;
    decision.adjusted_score = raw_score;
    return decision;
  }

  if (policy.late_policy == LatePolicy::disallow) {
    return std::unexpected(Error::make(ErrorCode::conflict, "late submissions are disallowed"));
  }

  decision.is_late = true;
  decision.phase = policy.has_olympiad_window ? SubmissionPhase::upsolve : SubmissionPhase::in_window;
  const std::int64_t late_us = submitted_at_us - *deadline;
  decision.days_late = (late_us + MICROS_PER_DAY - 1) / MICROS_PER_DAY;
  if (policy.late_policy == LatePolicy::penalty_per_day) {
    decision.penalty_percent = std::min(100.0, penalty_rate * static_cast<double>(decision.days_late));
    decision.adjusted_score = raw_score * (1.0 - (decision.penalty_percent / 100.0));
  } else {
    decision.adjusted_score = raw_score;
  }
  if (!std::isfinite(decision.adjusted_score) || decision.adjusted_score < 0.0) {
    decision.adjusted_score = 0.0;
  }
  return decision;
}

auto merge_gradebook_scores(const GradeLedger& previous, const SubmissionDecision& decision,
                            bool has_olympiad_window) -> GradeLedger {
  GradeLedger next = previous;
  if (decision.phase == SubmissionPhase::upsolve) {
    next.upsolve_score = std::max(next.upsolve_score, decision.adjusted_score);
  } else {
    next.in_window_score = std::max(next.in_window_score, decision.adjusted_score);
  }
  next.is_late = next.is_late || decision.is_late;
  next.final_score = has_olympiad_window ? next.in_window_score
                                         : std::max(next.in_window_score, next.upsolve_score);
  return next;
}

auto record_graded_submission(db::PgTransaction& tx, const authz::ActorContext& actor,
                              const GradedSubmission& submission) -> Result<GradedSubmissionOutcome> {
  auto assignment = load_assignment(tx, submission.assignment_id);
  if (!assignment.has_value()) {
    return std::unexpected(assignment.error());
  }
  auto allowed = authorize_grade_writer(tx, actor, assignment->classroom_id);
  if (!allowed.has_value()) {
    return std::unexpected(allowed.error());
  }
  if (!is_uuid_text(submission.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  auto account_lock = tx.acquire_advisory_xact_lock(
      advisory_key("account_closed:" + submission.principal_id));
  if (!account_lock.has_value()) {
    return std::unexpected(account_lock.error());
  }
  auto lock = tx.acquire_advisory_xact_lock(
      advisory_key("grade:" + assignment->assignment_id + ":" + submission.principal_id));
  if (!lock.has_value()) {
    return std::unexpected(lock.error());
  }
  auto now_us = load_server_now_us(tx);
  if (!now_us.has_value()) {
    return std::unexpected(now_us.error());
  }
  std::int64_t submitted_at_us = *now_us;
  if (submission.submitted_at_us.has_value()) {
    if (*submission.submitted_at_us < 0 || *submission.submitted_at_us > *now_us) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "submitted_at_us must not be in the future"));
    }
    submitted_at_us = *submission.submitted_at_us;
  }
  auto timing = load_accommodation_timing(tx, assignment->assignment_id, submission.principal_id);
  if (!timing.has_value()) {
    return std::unexpected(timing.error());
  }
  const std::array<db::PgParam, 2> key_params{
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(submission.principal_id),
  };
  auto timer_res = tx.exec_params(
      "SELECT trunc(extract(epoch from ends_at) * 1000000)::bigint::text"
      "  FROM olympiad_timer_sessions"
      " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid",
      key_params);
  if (!timer_res.has_value()) {
    return std::unexpected(timer_res.error());
  }
  SubmissionPolicy policy;
  policy.open_at_us = assignment->open_at_us;
  policy.due_at_us = assignment->due_at_us;
  policy.extended_due_at_us = timing->second;
  policy.has_olympiad_window = assignment->olympiad_window_seconds.has_value();
  policy.late_policy = assignment->late_policy;
  policy.penalty_percent_per_day = assignment->late_penalty_percent_per_day;
  if (timer_res->row_count() > 0) {
    auto ends_us = parse_db_int64(timer_res->text(0, 0));
    if (!ends_us.has_value()) {
      return std::unexpected(ends_us.error());
    }
    policy.timer_ends_at_us = *ends_us;
  }

  auto decision = evaluate_submission(policy, submitted_at_us, submission.raw_score);
  if (!decision.has_value()) {
    return std::unexpected(decision.error());
  }

  auto prev_res = tx.exec_params(
      "SELECT in_window_score::text, upsolve_score::text, final_score::text, late::text"
      "  FROM gradebook_entries"
      " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid"
      " FOR UPDATE",
      key_params);
  if (!prev_res.has_value()) {
    return std::unexpected(prev_res.error());
  }
  GradeLedger prev;
  if (prev_res->row_count() > 0) {
    auto in_w = parse_db_double(prev_res->text(0, 0));
    auto up = parse_db_double(prev_res->text(0, 1));
    auto fin = parse_db_double(prev_res->text(0, 2));
    if (!in_w.has_value() || !up.has_value() || !fin.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed stored gradebook score"));
    }
    prev.in_window_score = *in_w;
    prev.upsolve_score = *up;
    prev.final_score = *fin;
    prev.is_late = prev_res->text(0, 3) == "true" || prev_res->text(0, 3) == "t";
  }
  const GradeLedger merged = merge_gradebook_scores(prev, *decision, policy.has_olympiad_window);
  const std::array<db::PgParam, 6> upsert_params{
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(submission.principal_id),
      db::PgParam::text(format_double(merged.in_window_score)),
      db::PgParam::text(format_double(merged.upsolve_score)),
      db::PgParam::text(format_double(merged.final_score)),
      db::PgParam::text(merged.is_late ? "true" : "false"),
  };
  auto upserted = tx.exec_params(
      "INSERT INTO gradebook_entries ("
      "  assignment_id, principal_id, in_window_score, upsolve_score, final_score, late"
      ") VALUES ($1::uuid, $2::uuid, $3::double precision, $4::double precision, $5::double precision, $6::boolean)"
      " ON CONFLICT (assignment_id, principal_id) DO UPDATE SET"
      "  in_window_score = EXCLUDED.in_window_score,"
      "  upsolve_score = EXCLUDED.upsolve_score,"
      "  final_score = EXCLUDED.final_score,"
      "  late = EXCLUDED.late,"
      "  updated_at = now()",
      upsert_params);
  if (!upserted.has_value()) {
    return std::unexpected(upserted.error());
  }

  GradedSubmissionOutcome out;
  out.entry.assignment_id = assignment->assignment_id;
  out.entry.principal_id = submission.principal_id;
  out.entry.in_window_score = merged.in_window_score;
  out.entry.upsolve_score = merged.upsolve_score;
  out.entry.final_score = merged.final_score;
  out.entry.is_late = merged.is_late;
  out.decision = *decision;
  return out;
}

auto get_gradebook(db::PgTransaction& tx, const authz::ActorContext& actor,
                   std::string_view classroom_id, const PageRequest& page) -> Result<GradebookPage> {
  auto scope = require_classroom_manager(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  auto window = resolve_page(page);
  if (!window.has_value()) {
    return std::unexpected(window.error());
  }
  auto assignments = load_all_assignments(tx, scope->classroom_id);
  if (!assignments.has_value()) {
    return std::unexpected(assignments.error());
  }
  return fetch_gradebook_page_internal(tx, scope->classroom_id, *assignments, *window, "");
}

auto export_gradebook_csv(db::PgTransaction& tx, const authz::ActorContext& actor,
                          std::string_view classroom_id) -> Result<GradebookCsv> {
  auto scope = require_classroom_manager(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  const std::array<db::PgParam, 1> slug_params{db::PgParam::text(scope->classroom_id)};
  auto slug_res = tx.exec_params("SELECT slug FROM classrooms WHERE id = $1::uuid", slug_params);
  if (!slug_res.has_value()) {
    return std::unexpected(slug_res.error());
  }
  if (slug_res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "classroom not found"));
  }
  auto assignments = load_all_assignments(tx, scope->classroom_id);
  if (!assignments.has_value()) {
    return std::unexpected(assignments.error());
  }

  std::vector<std::string> header;
  header.push_back("principal_id");
  for (const auto& assignment : *assignments) {
    header.push_back(assignment.title + " [in_window]");
    header.push_back(assignment.title + " [upsolve]");
    header.push_back(assignment.title + " [final]");
    header.push_back(assignment.title + " [late]");
  }
  std::string csv = format_csv_row(header);

  std::string cursor;
  for (;;) {
    PageWindow window;
    window.limit = GRADEBOOK_EXPORT_PAGE_SIZE;
    window.offset = 0;
    auto page = fetch_gradebook_page_internal(tx, scope->classroom_id, *assignments, window, cursor);
    if (!page.has_value()) {
      return std::unexpected(page.error());
    }
    for (const auto& row : page->rows) {
      std::vector<std::string> cells;
      cells.reserve(1 + row.cells.size() * 4);
      cells.push_back(row.principal_id);
      for (const auto& cell : row.cells) {
        cells.push_back(format_double(cell.in_window_score));
        cells.push_back(format_double(cell.upsolve_score));
        cells.push_back(format_double(cell.final_score));
        cells.push_back(cell.is_late ? "true" : "false");
      }
      csv.append(format_csv_row(cells));
      if (csv.size() > MAX_GRADEBOOK_EXPORT_BYTES) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "gradebook export exceeds size limit"));
      }
    }
    if (!page->page_info.has_more) {
      break;
    }
    cursor = page->rows.back().principal_id;
  }

  GradebookCsv out;
  out.csv = std::move(csv);
  out.filename = "gradebook-" + std::string{slug_res->text(0, 0)} + ".csv";
  return out;
}

auto evaluate_submission_eligibility(db::PgTransaction& tx, const authz::ActorContext& actor,
                                     std::string_view classroom_id, std::string_view assignment_id,
                                     std::string_view principal_id)
    -> Result<SubmissionEligibility> {
  if (!is_uuid_text(classroom_id) || !is_uuid_text(assignment_id) ||
      !is_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid UUID argument"));
  }
  const bool service_caller =
      actor.kind == authz::ActorKind::service &&
      (actor.effective_caps.has(authz::Capability::submission_grade) ||
       actor.effective_caps.has(authz::Capability::submission_read) ||
       actor.effective_caps.has(authz::Capability::classroom_read));
  if (!service_caller) {
    auto allowed = is_self_or_manager(tx, actor, classroom_id, principal_id);
    if (!allowed.has_value()) {
      return std::unexpected(allowed.error());
    }
  }
  auto assignment = load_assignment(tx, assignment_id);
  if (!assignment.has_value()) {
    if (assignment.error().code == ErrorCode::not_found) {
      return SubmissionEligibility{.denial_code = "assignment_mismatch"};
    }
    return std::unexpected(assignment.error());
  }
  SubmissionEligibility verdict;
  verdict.late_policy = assignment->late_policy;
  if (assignment->classroom_id != classroom_id) {
    verdict.denial_code = "assignment_mismatch";
    return verdict;
  }
  const std::array<db::PgParam, 2> member_params{
      db::PgParam::text(classroom_id),
      db::PgParam::text(principal_id),
  };
  auto member = tx.exec_params(
      "SELECT 1 FROM classroom_members WHERE classroom_id = $1::uuid AND principal_id = $2::uuid",
      member_params);
  if (!member.has_value()) {
    return std::unexpected(member.error());
  }
  if (member->row_count() == 0) {
    verdict.denial_code = "not_member";
    return verdict;
  }
  auto accommodation = load_accommodation_timing(tx, assignment->assignment_id, principal_id);
  if (!accommodation.has_value()) {
    return std::unexpected(accommodation.error());
  }
  const std::array<db::PgParam, 2> timer_params{
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(principal_id),
  };
  auto timer = tx.exec_params(
      "SELECT trunc(extract(epoch from ends_at) * 1000000)::bigint::text"
      "  FROM olympiad_timer_sessions"
      " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid",
      timer_params);
  if (!timer.has_value()) {
    return std::unexpected(timer.error());
  }
  SubmissionPolicy policy;
  policy.open_at_us = assignment->open_at_us;
  policy.due_at_us = assignment->due_at_us;
  policy.extended_due_at_us = accommodation->second;
  policy.has_olympiad_window = assignment->olympiad_window_seconds.has_value();
  policy.late_policy = assignment->late_policy;
  policy.penalty_percent_per_day = assignment->late_penalty_percent_per_day;
  if (timer->row_count() > 0) {
    auto ends = parse_db_int64(timer->text(0, 0));
    if (!ends.has_value()) {
      return std::unexpected(ends.error());
    }
    policy.timer_ends_at_us = *ends;
  }
  auto now_us = load_server_now_us(tx);
  if (!now_us.has_value()) {
    return std::unexpected(now_us.error());
  }
  verdict.deadline_at_us = effective_deadline_us(policy);
  verdict.extra_time_seconds = static_cast<std::int32_t>(accommodation->first);
  verdict.extended_due_at_us = accommodation->second;
  auto decision = evaluate_submission(policy, *now_us, 0.0);
  if (!decision.has_value()) {
    const std::string& message = decision.error().message;
    if (message.find("not yet open") != std::string::npos) {
      verdict.denial_code = "not_open";
    } else if (message.find("timer") != std::string::npos) {
      verdict.denial_code = "timer_not_started";
    } else if (message.find("disallowed") != std::string::npos) {
      verdict.denial_code = "late_disallowed";
    } else {
      verdict.denial_code = "not_open";
    }
    return verdict;
  }
  verdict.allowed = true;
  verdict.in_olympiad_window =
      policy.has_olympiad_window && decision->phase == SubmissionPhase::in_window;
  verdict.denial_code = "ok";
  return verdict;
}

}  // namespace cms::classroom
