#include <cms/api/classroom.hpp>

#include <exception>
#include <string>
#include <string_view>
#include <utility>

#include <sqlpp23/sqlpp23.h>

#include <cms/api/authorize.hpp>

namespace cms::api {
namespace {

constexpr std::string_view ADMIN_KIND = "admin";
constexpr std::string_view LEARNER_KIND = "learner";

/// One row, because a membership names one actor on one side and the role on the other.
constexpr std::string_view SELECT_ROLE = R"(
SELECT role AS member_role FROM classroom_members
WHERE classroom_id = $1::uuid
  AND ((admin_id = $2::uuid AND $3 = 'admin') OR (learner_id = $2::uuid AND $3 = 'learner'))
LIMIT 1
)";

SQLPP_CREATE_NAME_TAG(member_role);
using member_role_row = ::sqlpp::result_row_t<::sqlpp::field_spec_t<member_role_t::_sqlpp_name_tag, ::sqlpp::text>>;

}  // namespace

auto classroom_role_of(db::connection& database, std::string_view member_kind, std::string_view member_id,
                       std::string_view classroom_id) -> Result<std::optional<ClassroomRole>> {
  // The membership carries one id column per account kind, so the query tests the pair the kind names and
  // reads nothing for any other kind: an account outside the three kinds is no member anywhere.
  if (member_kind != ADMIN_KIND && member_kind != LEARNER_KIND) {
    return std::optional<ClassroomRole>{};
  }
  try {
    auto rows = database.query_text(
        std::string{SELECT_ROLE},
        {std::string{classroom_id}, std::string{member_id}, std::string{member_kind}});
    for (const auto& row : ::sqlpp::result_t<db::result, member_role_row>{std::move(rows)}) {
      return classroom_role_from_text(row.member_role);
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return std::optional<ClassroomRole>{};
}

auto authorize_in_classroom(db::connection& database, const Actor& actor, std::string_view classroom_id,
                            Capability capability) -> Result<void> {
  if (authorize(database, actor.kind, actor.id, capability)) {
    return {};
  }
  const auto role = classroom_role_of(database, actor.kind, actor.id, classroom_id);
  if (!role) {
    return std::unexpected(role.error());
  }
  if (!role->has_value()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "this account is no member of the classroom " +
                                           std::string{classroom_id}));
  }
  if (!classroom_role_capabilities(**role).has(capability)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "the " + std::string{classroom_role_name(**role)} + " role in this classroom grants no " +
            std::string{capability_name(capability)}));
  }
  return {};
}

}  // namespace cms::api
