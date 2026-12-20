#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <cms/error.hpp>

namespace cms::generate {

/// @brief What each group is worth, derived from the cost class of the method that earns it.
///
/// The points are not chosen per task: the weights of the groups a task actually has are normalised so they
/// add up to 100, and the remainder of integer rounding goes to the strongest group. That is what makes a
/// weak method earn very little and the cheapest method earn the whole task without anyone typing a number.
///
/// @param classes The cost class each group requires, in the order the groups are numbered.
/// @param weights The weight of each class, read from `content/scoring.json`.
/// @return One points value per class, adding up to 100, or the refusal naming a class the table does not carry.
[[nodiscard]] auto derive_points(const std::vector<std::string>& classes,
                                 const std::map<std::string, std::int32_t>& weights) -> Result<std::vector<std::int32_t>>;

/// @brief Reads `scoring.json` from the content root: the weight every cost class carries.
///
/// Content, not code: a different ladder is a different file, and no weight is decided in a binary.
[[nodiscard]] auto read_scoring_weights(const std::filesystem::path& content_root)
    -> Result<std::map<std::string, std::int32_t>>;

}  // namespace cms::generate
