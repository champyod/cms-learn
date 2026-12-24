#pragma once

#include <cstdint>
#include <string_view>

#include <google/protobuf/timestamp.pb.h>

#include <cms/error.hpp>

namespace cms::control {

/// @brief Converts Unix microseconds to a protobuf Timestamp.
[[nodiscard]] auto unix_micros_to_timestamp(std::int64_t unix_micros)
    -> google::protobuf::Timestamp;

/// @brief Returns the current UTC time as a protobuf Timestamp.
[[nodiscard]] auto now_timestamp() -> google::protobuf::Timestamp;

/// @brief Converts a protobuf Timestamp to Unix microseconds for audit time filters.
[[nodiscard]] auto timestamp_to_unix_micros(const google::protobuf::Timestamp& timestamp)
    -> Result<std::int64_t>;

/// @brief Parses PostgreSQL `timestamptz::text` output into a protobuf Timestamp.
[[nodiscard]] auto parse_postgres_timestamptz(std::string_view text)
    -> Result<google::protobuf::Timestamp>;

}  // namespace cms::control
