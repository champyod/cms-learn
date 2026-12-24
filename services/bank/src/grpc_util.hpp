#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <google/protobuf/timestamp.pb.h>

#include <cms/authz/policy.hpp>
#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/v1/bank.pb.h>
#include <cms/v1/common.pb.h>

namespace cms::bank::grpc_util {

/// @brief Converts a verified assertion call into the core actor context.
/// @param call Verified caller from cms::rpc.
/// @return Actor context or permission_denied when a capability name is unknown.
///
/// Assertion claims carry no organization or classroom membership lists and bank owns no
/// membership table, so `org_memberships` and `classroom_memberships` stay empty here:
/// organization- and classroom-scoped visibility grants cannot match over gRPC; only public and
/// principal grants match (plus the machine-service published-task read bypass).
[[nodiscard]] auto actor_from_call(const rpc::VerifiedCall& call) -> Result<authz::ActorContext>;

/// @brief Converts epoch microseconds to a protobuf Timestamp.
[[nodiscard]] auto timestamp_from_us(std::int64_t epoch_us) -> google::protobuf::Timestamp;

/// @brief Parses a PostgreSQL timestamptz text rendering into a protobuf Timestamp.
[[nodiscard]] auto timestamp_from_pg_text(std::string_view text)
    -> Result<google::protobuf::Timestamp>;

/// @brief Converts a protobuf Timestamp to epoch microseconds.
[[nodiscard]] auto microseconds_from_timestamp(const google::protobuf::Timestamp& timestamp)
    -> Result<std::int64_t>;

/// @brief Parses an opaque `off:<n>` or plain `<n>` page token into an offset.
[[nodiscard]] auto parse_page_offset(std::string_view token) -> Result<std::int64_t>;

/// @brief Parses a task kind enumerator into its stored spelling.
[[nodiscard]] auto parse_task_kind(cms::v1::TaskKind kind) -> Result<std::string>;

/// @brief Parses a checker kind enumerator into its stored spelling.
[[nodiscard]] auto parse_checker_kind(cms::v1::CheckerKind kind) -> Result<std::string>;

/// @brief Parses an origin enumerator into its stored spelling.
[[nodiscard]] auto parse_origin(cms::v1::TaskOrigin origin) -> Result<std::string>;

/// @brief Parses a language enumerator into its stored token.
[[nodiscard]] auto parse_language_id(cms::v1::LanguageId language) -> Result<std::string>;

/// @brief Maps a stored language token back to its wire enumerator.
[[nodiscard]] auto to_language_id(std::string_view language) -> cms::v1::LanguageId;

}  // namespace cms::bank::grpc_util
