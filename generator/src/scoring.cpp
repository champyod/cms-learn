#include <cms/generate/scoring.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <simdjson.h>

namespace cms::generate {
namespace {

constexpr std::int64_t WHOLE_SCORE = 100;

}  // namespace

auto read_scoring_weights(const std::filesystem::path& content_root) -> Result<std::map<std::string, std::int32_t>> {
  const auto file = content_root / "scoring.json";
  auto stream = std::ifstream{file, std::ios::binary};
  if (!stream) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "the scoring weights cannot be read: " + file.string()));
  }
  auto buffer = std::ostringstream{};
  buffer << stream.rdbuf();
  const auto padded = simdjson::padded_string{buffer.str()};
  auto parser = simdjson::dom::parser{};
  auto document = simdjson::dom::element{};
  if (parser.parse(padded).get(document) != simdjson::SUCCESS) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the scoring weights are not valid JSON: " + file.string()));
  }
  auto entries = simdjson::dom::array{};
  if (document.at_key("weights").get_array().get(entries) != simdjson::SUCCESS) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the scoring weights carry no weights array: " + file.string()));
  }
  auto weights = std::map<std::string, std::int32_t>{};
  for (const auto entry : entries) {
    auto object = simdjson::dom::object{};
    if (entry.get_object().get(object) != simdjson::SUCCESS) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "a scoring weight is not a JSON object: " + file.string()));
    }
    const auto form = object.at_key("form").get_string();
    const auto weight = object.at_key("weight").get_int64();
    if (form.error() != simdjson::SUCCESS || weight.error() != simdjson::SUCCESS) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "a scoring weight names no form or no weight: " + file.string()));
    }
    weights[std::string{form.value_unsafe()}] = static_cast<std::int32_t>(weight.value_unsafe());
  }
  if (weights.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the scoring weights are empty: " + file.string()));
  }
  return weights;
}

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
  if (total_weight <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the cost classes the groups name add up to a weight of nothing in "
                                       "content/scoring.json, so no group can be worth a share of the whole score"));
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
