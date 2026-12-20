#include <cms/api/task_publish.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <simdjson.h>
#include <sqlpp23/sqlpp23.h>

#include <cms/api/authorize.hpp>
#include <cms/db/tables.hpp>
#include <cms/db/task_predicate.hpp>

namespace cms::api {
namespace {

using simdjson::dom::element;
using simdjson::dom::object;

constexpr std::string_view BY_GROUPS = "subtasks";
constexpr std::string_view PUBLISHED = "published";
constexpr std::int64_t WHOLE_SCORE = 100;
constexpr std::int64_t EVERYONE = 0;

/// @brief One group as the specification row states it: where it sits, what it is worth, and the bounds it narrows.
struct Group {
  std::int64_t position{0};
  std::int64_t points{0};
  std::optional<std::int64_t> min_n;
  std::optional<std::int64_t> max_n;
  std::optional<std::int64_t> value_min;
  std::optional<std::int64_t> value_max;
};

template <typename T = void>
auto refusal(std::string_view message) -> Result<T> {
  return std::unexpected(Error::make(ErrorCode::invalid_argument, message));
}

auto bound_or_absent(const object& group, std::string_view key) -> Result<std::optional<std::int64_t>> {
  auto raw = element{};
  if (group.at_key(key).get(raw) != simdjson::SUCCESS) {
    return std::optional<std::int64_t>{};
  }
  std::int64_t value = 0;
  if (raw.get_int64().get(value) != simdjson::SUCCESS) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a stored group's " + std::string{key} + " is not a whole number"));
  }
  return std::optional<std::int64_t>{value};
}

/// @return Every group the stored specification states, or the refusal naming the group that could not be read.
auto read_groups(std::string_view specification) -> Result<std::vector<Group>> {
  auto document = simdjson::dom::parser{};
  element root{};
  if (document.parse(specification).get(root) != simdjson::SUCCESS) {
    return refusal<std::vector<Group>>("the stored specification is not JSON, so its groups cannot be read");
  }
  auto groups = simdjson::dom::array{};
  if (root.get_object().at_key("subtasks").get_array().get(groups) != simdjson::SUCCESS) {
    return refusal<std::vector<Group>>("the stored specification states no groups, and a task scored by its groups needs at least one");
  }
  auto read = std::vector<Group>{};
  for (const auto entry : groups) {
    auto group = object{};
    if (entry.get_object().get(group) != simdjson::SUCCESS) {
      return refusal<std::vector<Group>>("a stored group is not a JSON object");
    }
    auto one = Group{};
    const auto position = bound_or_absent(group, "position");
    if (!position || !position->has_value()) {
      return refusal<std::vector<Group>>("a stored group names no position");
    }
    const auto points = bound_or_absent(group, "points");
    if (!points || !points->has_value()) {
      return refusal<std::vector<Group>>("a stored group states no points");
    }
    one.position = **position;
    one.points = **points;
    const auto min_n = bound_or_absent(group, "min_n");
    const auto max_n = bound_or_absent(group, "max_n");
    const auto value_min = bound_or_absent(group, "value_min");
    const auto value_max = bound_or_absent(group, "value_max");
    for (const auto& result : {min_n, max_n, value_min, value_max}) {
      if (!result) {
        return std::unexpected(result.error());
      }
    }
    one.min_n = *min_n;
    one.max_n = *max_n;
    one.value_min = *value_min;
    one.value_max = *value_max;
    read.push_back(one);
  }
  auto total = std::int64_t{0};
  for (const auto& group : read) {
    total += group.points;
  }
  if (total != WHOLE_SCORE) {
    return refusal<std::vector<Group>>("the stored groups are worth " + std::to_string(total) + " points and a task is scored out of " +
                   std::to_string(WHOLE_SCORE) + ", so they cannot be copied into it");
  }
  return read;
}

struct Derived {
  std::int64_t time_limit_ms{0};
  std::int64_t memory_used_mb{0};
  std::int64_t memory_reserved_mb{0};
  std::string specification;
};

/// @return What step 3 derived for @p job_id, or the refusal naming what is missing.
auto read_derived(db::connection& database, std::int64_t job_id) -> Result<Derived> {
  auto found = std::optional<Derived>{};
  for (const auto& row :
       database(sqlpp::select(db::generationSpecifications.timeLimitMs,
                              db::generationSpecifications.memoryUsedLimitMb,
                              db::generationSpecifications.memoryReservedLimitMb,
                              db::generationSpecifications.specification)
                    .from(db::generationSpecifications)
                    .where(db::generationSpecifications.jobId == job_id))) {
    found = Derived{.time_limit_ms = static_cast<std::int64_t>(row.timeLimitMs),
                    .memory_used_mb = static_cast<std::int64_t>(row.memoryUsedLimitMb),
                    .memory_reserved_mb = static_cast<std::int64_t>(row.memoryReservedLimitMb),
                    .specification = std::string{row.specification}};
  }
  if (!found) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "generation job " + std::to_string(job_id) + " derived no specification"));
  }
  return *found;
}

auto has_verified_certificate(db::connection& database, std::string_view task_id, std::int64_t task_version)
    -> Result<void> {
  auto found = false;
  for (const auto& row : database(sqlpp::select(db::generationCertificates.outcome)
                                      .from(db::generationCertificates)
                                      .where(db::generationCertificates.taskId == std::string{task_id} &&
                                             db::generationCertificates.taskVersion == task_version))) {
    if (std::string{row.outcome} == "verified") {
      found = true;
    }
  }
  if (!found) {
    return refusal("task " + std::string{task_id} + " version " + std::to_string(task_version) +
                   " has no verified certificate, so nothing derived for it may reach a student");
  }
  return {};
}

/// @return The score mode the task declares, so publishing can refuse a task whose groups nothing would score.
auto score_mode_of(db::connection& database, std::string_view task_id, std::int64_t task_version)
    -> Result<std::string> {
  auto chosen = std::optional<std::string>{};
  for (const auto& row : database(sqlpp::select(db::taskFieldValues.value)
                                      .from(db::taskFieldValues)
                                      .where(db::taskFieldValues.taskId == std::string{task_id} &&
                                             db::taskFieldValues.taskVersion == task_version &&
                                             db::taskFieldValues.fieldKey == std::string{"score_mode"}))) {
    auto text = std::string{row.value};
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
      text = text.substr(1, text.size() - 2);
    }
    chosen = text;
  }
  if (!chosen) {
    return refusal<std::string>("task " + std::string{task_id} + " version " + std::to_string(task_version) +
                   " declares no score mode, so its groups cannot be scored");
  }
  return *chosen;
}

/// @brief The prose step 4 wrote, by kind and locale, or the refusal naming what the job did not write.
struct Wrote {
  std::vector<std::pair<std::string, std::string>> titles;
  std::vector<std::pair<std::string, std::string>> statements;
};

auto read_prose(db::connection& database, std::int64_t job_id) -> Result<Wrote> {
  auto wrote = Wrote{};
  for (const auto& row : database(sqlpp::select(db::generationArtefacts.kind, db::generationArtefacts.locale,
                                               db::generationArtefacts.inlineText)
                                      .from(db::generationArtefacts)
                                      .where(db::generationArtefacts.jobId == job_id &&
                                             db::generationArtefacts.step == std::int16_t{4}))) {
    if (!row.inlineText.has_value() || !row.locale.has_value()) {
      continue;
    }
    const auto kind = std::string{row.kind};
    const auto locale = std::string{*row.locale};
    const auto text = std::string{*row.inlineText};
    if (kind == "title") {
      wrote.titles.emplace_back(locale, text);
    }
    if (kind == "statement") {
      wrote.statements.emplace_back(locale, text);
    }
  }
  if (wrote.statements.empty()) {
    return refusal<Wrote>("generation job " + std::to_string(job_id) +
                          " wrote no statement, so the task has nothing a student could read");
  }
  return wrote;
}

void write_prose(db::connection& database, std::string_view task_id, std::int64_t task_version,
                 const Wrote& wrote) {
  // A title is one row per locale, and the task has a column for each language it publishes in.
  for (const auto& [locale, text] : wrote.titles) {
    const auto column = std::string{locale == "en" ? "title_en" : (locale == "th" ? "title_th" : "")};
    if (column.empty()) {
      continue;
    }
    database.execute_text("UPDATE tasks SET " + column + " = $2 WHERE id = $1 AND version = $3",
                          {std::string{task_id}, text, static_cast<std::int64_t>(task_version)});
  }
  for (const auto& [locale, text] : wrote.statements) {
    database.execute_text(
        "INSERT INTO task_statements (task_id, task_version, locale, body) VALUES ($1, $2, $3, $4) "
        "ON CONFLICT (task_id, task_version, locale) DO UPDATE SET body = excluded.body",
        {std::string{task_id}, static_cast<std::int64_t>(task_version), locale, text});
  }
}

void write_task(db::connection& database, std::string_view task_id, std::int64_t task_version,
                const Derived& derived) {
  database.execute_text(
      "UPDATE tasks SET time_limit_ms = $2, memory_used_limit_mb = $3, memory_reserved_limit_mb = $4, "
      "status = $5 WHERE id = $1 AND version = $6",
      {std::string{task_id}, derived.time_limit_ms, derived.memory_used_mb, derived.memory_reserved_mb,
       std::string{PUBLISHED}, static_cast<std::int64_t>(task_version)});
}

void write_groups(db::connection& database, std::string_view task_id, std::int64_t task_version,
                  const std::vector<Group>& groups) {
  // One statement per group, and each one replaces the row it lands on: the task may already carry a group at that
  // position from an earlier run, and a second publish must correct it rather than fail on the key it already has.
  for (const auto& group : groups) {
    database.execute_text(
        "INSERT INTO task_subtasks (task_id, task_version, position, points, min_n, max_n, value_min, value_max) "
        "VALUES ($1, $2, $3, $4, $5, $6, $7, $8) "
        "ON CONFLICT (task_id, task_version, position) DO UPDATE SET points = excluded.points, "
        "min_n = excluded.min_n, max_n = excluded.max_n, value_min = excluded.value_min, "
        "value_max = excluded.value_max",
        {std::string{task_id}, static_cast<std::int64_t>(task_version), group.position, group.points,
         group.min_n.has_value() ? db::bound_value{*group.min_n} : db::bound_value{nullptr},
         group.max_n.has_value() ? db::bound_value{*group.max_n} : db::bound_value{nullptr},
         group.value_min.has_value() ? db::bound_value{*group.value_min} : db::bound_value{nullptr},
         group.value_max.has_value() ? db::bound_value{*group.value_max} : db::bound_value{nullptr}});
  }
}

/// @return The task's origin and whether an approver is recorded on it; the pair the publish gate asks for.
auto read_origin_and_approval(db::connection& database, std::string_view task_id,
                              std::int64_t task_version)
    -> Result<std::pair<std::string, bool>> {
  try {
    for (const auto& row : database(sqlpp::select(db::tasks.origin, db::tasks.approvedBy)
                                        .from(db::tasks)
                                        .where(db::tasks.id == std::string{task_id} &&
                                               db::tasks.version == task_version))) {
      return std::pair{std::string{row.origin}, row.approvedBy.has_value()};
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return std::unexpected(Error::make(ErrorCode::not_found,
                                     "no task " + std::string{task_id} + " version " +
                                         std::to_string(task_version)));
}

}  // namespace

auto publish_generated_task(db::connection& database, const Actor& actor, std::string_view task_id,
                            std::int64_t task_version, std::int64_t job_id, bool approval_needed)
    -> Result<void> {
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::content_publish);
  if (!allowed) {
    return allowed;
  }
  if (approval_needed) {
    const auto task = read_origin_and_approval(database, task_id, task_version);
    if (!task) {
      return std::unexpected(task.error());
    }
    if (task->first == cms::db::GENERATED_ORIGIN && !task->second) {
      return refusal("task " + std::string{task_id} + " version " + std::to_string(task_version) +
                     " is a generated task that needs an administrator's approval before it can be published");
    }
  }
  const auto mode = score_mode_of(database, task_id, task_version);
  if (!mode) {
    return std::unexpected(mode.error());
  }
  if (*mode != BY_GROUPS) {
    return refusal("this task counts its marks by " + *mode + ", and a task carries groups only when it scores by " +
                   std::string{BY_GROUPS});
  }
  const auto certificate = has_verified_certificate(database, task_id, task_version);
  if (!certificate) {
    return certificate;
  }
  const auto derived = read_derived(database, job_id);
  if (!derived) {
    return std::unexpected(derived.error());
  }
  const auto groups = read_groups(derived->specification);
  if (!groups) {
    return std::unexpected(groups.error());
  }
  const auto wrote = read_prose(database, job_id);
  if (!wrote) {
    return std::unexpected(wrote.error());
  }
  write_task(database, task_id, task_version, *derived);
  write_groups(database, task_id, task_version, *groups);
  write_prose(database, task_id, task_version, *wrote);
  database.execute_text(
      "INSERT INTO task_visibility (task_id, principal_id) VALUES ($1, $2) ON CONFLICT DO NOTHING",
      {std::string{task_id}, EVERYONE});
  return {};
}

}  // namespace cms::api
