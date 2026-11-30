#include <cms/generate/scoring.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace cms::generate {
namespace {

constexpr std::int64_t WHOLE_SCORE = 100;

}  // namespace

auto derive_points(const std::vector<std::string>& classes,
                   const std::map<std::string, std::int32_t>& weights) -> Result<std::vector<std::int32_t>> {
  if (classes.empty()) {
    return std::vector<std::int32_t>{};
  }
  auto total_weight = std::int64_t{0};
  for (const auto& cost_class : classes) {
    const auto found = weights.find(cost_class);
    if (found == weights.end()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "the cost class \"" + cost_class +
                                             "\" carries no weight in content/scoring.json, so the group it "
                                             "describes cannot be scored"));
    }
    if (found->second <= 0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "the cost class \"" + cost_class + "\" carries a weight of " +
                                             std::to_string(found->second) + ", and a group must be worth something"));
    }
    total_weight += found->second;
  }

  // Floor first, then hand the remainder to the largest fractional parts, so the total is exactly the whole score.
  auto points = std::vector<std::int32_t>{};
  auto remainders = std::vector<std::pair<std::int64_t, std::size_t>>{};
  auto awarded = std::int64_t{0};
  for (std::size_t index = 0; index < classes.size(); ++index) {
    const auto weight = static_cast<std::int64_t>(weights.at(classes[index]));
    const auto share = WHOLE_SCORE * weight / total_weight;
    const auto rest = WHOLE_SCORE * weight % total_weight;
    points.push_back(static_cast<std::int32_t>(share));
    awarded += share;
    remainders.emplace_back(rest, index);
  }
  std::sort(remainders.begin(), remainders.end(), [](const auto& left, const auto& right) {
    // A larger remainder first; on a tie the stronger class takes it, which is the larger weight.
    if (left.first != right.first) {
      return left.first > right.first;
    }
    return left.second > right.second;
  });
  auto leftover = WHOLE_SCORE - awarded;
  for (std::size_t index = 0; index < remainders.size() && leftover > 0; ++index, --leftover) {
    points[remainders[index].second] += 1;
  }
  return points;
}

}  // namespace cms::generate
