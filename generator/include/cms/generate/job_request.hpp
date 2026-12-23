#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include <cms/db/connection.hpp>
#include <cms/error.hpp>

namespace cms::generate {

inline constexpr std::size_t MAX_BRIEF_CHARS = 2000;
inline constexpr std::size_t MAX_DESCRIPTION_CHARS = 16000;

/// @brief The request one generation job records on its own row before any model call.
struct GenerationJobRequest {
  std::string task_id;
  std::int32_t task_version{0};
  std::string brief;
  std::string description;
};

/// @brief Validates the job row's text limits and trimmed form before the database sees them.
/// @return Nothing when the row fits, or the refusal naming every field that does not.
[[nodiscard]] auto validate_job_request(std::string_view brief, std::string_view description)
    -> Result<void>;

/// @brief Inserts one queued generation job for a task version.
/// @return The new job id, or the refusal that stopped the write.
[[nodiscard]] auto enqueue_job(cms::db::connection& database, const GenerationJobRequest& request)
    -> Result<std::int64_t>;

}  // namespace cms::generate
