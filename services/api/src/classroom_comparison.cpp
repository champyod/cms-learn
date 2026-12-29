#include <cms/api/classroom_comparison.hpp>

#include <exception>
#include <string>
#include <utility>
#include <vector>

#include <sqlpp23/sqlpp23.h>

#include <cms/api/classroom.hpp>
#include <cms/capability.hpp>

namespace cms::api {
namespace {

constexpr std::string_view INSERT_COMPARISON = R"(
INSERT INTO submission_comparisons
  (classroom_id, task_id, task_version, left_submission, right_submission, token_window, shared, smaller)
VALUES ($1::uuid, $2, $3::integer, $4::uuid, $5::uuid, $6::integer, $7::integer, $8::integer)
ON CONFLICT (left_submission, right_submission, token_window) DO UPDATE
  SET shared = EXCLUDED.shared, smaller = EXCLUDED.smaller, computed_at = now()
)";

constexpr std::string_view SELECT_COMPARISONS = R"(
SELECT left_submission AS left_id, right_submission AS right_id, token_window, shared, smaller
FROM submission_comparisons
WHERE classroom_id = $1::uuid AND task_id = $2 AND task_version = $3::integer
ORDER BY token_window, shared DESC
)";

SQLPP_CREATE_NAME_TAG(left_id);
SQLPP_CREATE_NAME_TAG(right_id);
SQLPP_CREATE_NAME_TAG(token_window);
SQLPP_CREATE_NAME_TAG(shared);
SQLPP_CREATE_NAME_TAG(smaller);

using comparison_row =
    ::sqlpp::result_row_t<::sqlpp::field_spec_t<left_id_t::_sqlpp_name_tag, ::sqlpp::text>,
                          ::sqlpp::field_spec_t<right_id_t::_sqlpp_name_tag, ::sqlpp::text>,
                          ::sqlpp::field_spec_t<token_window_t::_sqlpp_name_tag, ::sqlpp::integral>,
                          ::sqlpp::field_spec_t<shared_t::_sqlpp_name_tag, ::sqlpp::integral>,
                          ::sqlpp::field_spec_t<smaller_t::_sqlpp_name_tag, ::sqlpp::integral>>;

}  // namespace

auto record_comparison(db::connection& database, const Actor& actor, std::string_view classroom_id,
                       std::string_view task_id, std::int64_t task_version, std::string_view left_submission,
                       std::string_view right_submission, const TokenSimilarity& score) -> Result<void> {
  const auto allowed = authorize_in_classroom(database, actor, classroom_id, Capability::submission_read);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  try {
    database.execute_text(std::string{INSERT_COMPARISON},
                          {std::string{classroom_id}, std::string{task_id}, std::to_string(task_version),
                           std::string{left_submission}, std::string{right_submission},
                           std::to_string(score.window), std::to_string(score.shared),
                           std::to_string(score.smaller)});
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return {};
}

auto comparisons_in(db::connection& database, const Actor& actor, std::string_view classroom_id,
                    std::string_view task_id, std::int64_t task_version) -> Result<std::vector<ComparisonRow>> {
  const auto allowed = authorize_in_classroom(database, actor, classroom_id, Capability::submission_read);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  auto rows = std::vector<ComparisonRow>{};
  try {
    auto result = database.query_text(std::string{SELECT_COMPARISONS},
                                      {std::string{classroom_id}, std::string{task_id},
                                       std::to_string(task_version)});
    for (const auto& row : ::sqlpp::result_t<db::result, comparison_row>{std::move(result)}) {
      rows.push_back(ComparisonRow{.left_submission = std::string{row.left_id},
                                   .right_submission = std::string{row.right_id},
                                   .token_window = row.token_window,
                                   .shared = row.shared,
                                   .smaller = row.smaller});
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return rows;
}

}  // namespace cms::api
