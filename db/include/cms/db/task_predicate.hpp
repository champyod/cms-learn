#pragma once

#include <cms/db/tables.hpp>

#include <string>
#include <string_view>

#include <sqlpp23/sqlpp23.h>

namespace cms::db {

/// The origin value a generated task carries.
inline constexpr std::string_view GENERATED_ORIGIN = "ai";

/// @brief The one approval condition every serving query applies (ADR 0073).
///
/// When approval is required, a generated task without an approver is unservable; a task of any other origin
/// and any approval mode that does not require it pass.
[[nodiscard]] inline auto approval_satisfied(bool approval_needed) {
  return sqlpp::value(!approval_needed) || tasks.origin != std::string{GENERATED_ORIGIN} ||
         tasks.approvedBy.is_not_null();
}

}  // namespace cms::db
