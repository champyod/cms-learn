#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <sqlpp23/sqlpp23.h>

#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>

namespace cms::generate::test {

/// @brief Writes one queued generation job for a task version.
/// @return The job's id, which every artefact row hangs from.
[[nodiscard]] inline auto prepare_job(cms::db::connection& database, std::string_view task_id)
    -> std::int64_t {
  database.execute_text("INSERT INTO generation_jobs (task_id, task_version) VALUES ($1, 1)",
                        {std::string{task_id}});
  auto job = std::int64_t{0};
  for (const auto& row : database(sqlpp::select(cms::db::generationJobs.id)
                                      .from(cms::db::generationJobs)
                                      .where(cms::db::generationJobs.taskId == std::string{task_id})
                                      .order_by(cms::db::generationJobs.id.desc())
                                      .limit(1))) {
    job = row.id;
  }
  return job;
}

}  // namespace cms::generate::test
