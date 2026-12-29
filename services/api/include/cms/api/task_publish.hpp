#pragma once

#include <cstdint>
#include <string_view>

#include <cms/api/actor.hpp>
#include <cms/db/connection.hpp>
#include <cms/error.hpp>

namespace cms::api {

/// @brief Copies what the plan derived into its task, then makes that version visible to everyone.
///
/// The worker never writes a task: it holds the model key and reads untrusted answers, so it writes only the
/// generation record. This step is the one that turns a certified record into the task a student opens, and it runs
/// under the publishing capability rather than the worker's.
///
/// @param task_id the task the job was run for.
/// @param task_version that task's version.
/// @param job_id the generation job whose specification row carries the limits and groups.
/// @param approval_needed True when a generated task needs an administrator's approval before publishing (ADR 0073).
/// @return Success, or the refusal that stopped it: no verified certificate, no specification row, an unapproved
/// generated task, or a task that is not there.
[[nodiscard]] auto publish_generated_task(db::connection& database, const Actor& actor, std::string_view task_id,
                                          std::int64_t task_version, std::int64_t job_id,
                                          bool approval_needed) -> Result<void>;

}  // namespace cms::api
