#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <cms/error.hpp>

namespace cms::generate {

/// @brief The `cms.v1.GeneratorJobCommand` published on CMS_GENERATOR_JOBS.
struct GeneratorJobCommand {
  std::string idempotency_key;
  std::int64_t job_id{0};
  std::string task_id;
  std::int32_t task_version{0};
  std::string request_id;
  std::string traceparent;
  std::int64_t deadline_unix_ms{0};
  std::int64_t enqueued_unix_ms{0};
};

/// @brief The `cms.v1.GeneratorCancelCommand` published on CMS_GENERATOR_CANCEL.
struct GeneratorCancelCommand {
  std::string idempotency_key;
  std::int64_t job_id{0};
  std::string cancel_reason;
  std::string request_id;
  std::string traceparent;
  std::int64_t requested_unix_ms{0};
};

/// @brief The raw protobuf payload of a job command.
[[nodiscard]] auto encode_generator_job_command(const GeneratorJobCommand& command)
    -> std::vector<std::uint8_t>;

/// @brief Decodes a raw `cms.v1.GeneratorJobCommand` payload.
[[nodiscard]] auto decode_generator_job_command(std::span<const std::uint8_t> payload)
    -> Result<GeneratorJobCommand>;

/// @brief The raw protobuf payload of a cancel command.
[[nodiscard]] auto encode_generator_cancel_command(const GeneratorCancelCommand& command)
    -> std::vector<std::uint8_t>;

/// @brief Decodes a raw `cms.v1.GeneratorCancelCommand` payload.
[[nodiscard]] auto decode_generator_cancel_command(std::span<const std::uint8_t> payload)
    -> Result<GeneratorCancelCommand>;

}  // namespace cms::generate
