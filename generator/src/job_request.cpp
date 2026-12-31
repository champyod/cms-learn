#include <cms/generate/job_request.hpp>

#include <exception>
#include <string>

#include <sqlpp23/sqlpp23.h>

#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>

namespace cms::generate {
namespace {

auto character_count(std::string_view text) -> std::size_t {
  auto count = std::size_t{0};
  for (const auto character : text) {
    if ((static_cast<unsigned char>(character) & 0xC0U) != 0x80U) {
      ++count;
    }
  }
  return count;
}

auto trim_refusal(std::string_view field, std::string_view value, std::size_t limit)
    -> std::string {
  if (!value.empty() && (value.front() == ' ' || value.back() == ' ')) {
    return std::string{field} + " must be trimmed: its first or last character is a space";
  }
  const auto count = character_count(value);
  if (count > limit) {
    return std::string{field} + " holds " + std::to_string(count) + " character(s), above the limit of " +
           std::to_string(limit);
  }
  return {};
}

using job_id_tag = ::sqlpp::name_tag_of_t<cms::db::GenerationJobs_::Id>;
using inserted_job = ::sqlpp::result_row_t<::sqlpp::field_spec_t<job_id_tag, ::sqlpp::integral>>;

}  // namespace

auto validate_job_request(std::string_view brief, std::string_view description) -> Result<void> {
  auto problems = std::string{};
  const auto add = [&problems](const std::string& problem) {
    if (problem.empty()) {
      return;
    }
    if (!problems.empty()) {
      problems += "; ";
    }
    problems += problem;
  };
  add(trim_refusal("brief", brief, MAX_BRIEF_CHARS));
  add(trim_refusal("description", description, MAX_DESCRIPTION_CHARS));
  if (!problems.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the generation job request is refused: " + problems));
  }
  return {};
}

auto enqueue_job(cms::db::connection& database, const GenerationJobRequest& request)
    -> Result<std::int64_t> {
  if (request.task_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a generation job names a task"));
  }
  if (request.task_version <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a generation job names a positive task version"));
  }
  if (const auto valid = validate_job_request(request.brief, request.description); !valid) {
    return std::unexpected(valid.error());
  }
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, inserted_job>{database.query_text(
        "INSERT INTO generation_jobs (task_id, task_version, brief, description) "
        "VALUES ($1, $2, $3, $4) RETURNING id",
        {request.task_id, static_cast<std::int64_t>(request.task_version), request.brief,
         request.description})};
    if (rows.empty()) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "the generation job was written but its id could not be read back"));
    }
    database.execute_text("SELECT pg_notify('generator_wake', 'enqueue')", {});
    return rows.front().id;
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

}  // namespace cms::generate
