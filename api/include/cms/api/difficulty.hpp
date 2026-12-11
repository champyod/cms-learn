#pragma once

#include <cstdint>

namespace cms::api {

/// The difficulty scale, and the edges every admin surface accepts.
///
/// One definition for two readers that used to carry it separately: the form that saves a draft refuses a
/// value off the scale, and the filter that parses a level band refuses the same value. `content/schema/
/// task.schema.json` states the same minimum and maximum again, which is legitimate — a JSON Schema cannot
/// include a C++ header — but everything written in C++ reads this one.
inline constexpr std::int32_t DIFFICULTY_MINIMUM = 800;
inline constexpr std::int32_t DIFFICULTY_MAXIMUM = 3500;
inline constexpr std::int32_t DIFFICULTY_STEP = 100;

/// @brief Whether @p value sits on the scale: inside the edges, and on a step of it.
[[nodiscard]] constexpr auto is_difficulty_edge(std::int32_t value) noexcept -> bool {
  return value >= DIFFICULTY_MINIMUM && value <= DIFFICULTY_MAXIMUM && value % DIFFICULTY_STEP == 0;
}

}  // namespace cms::api
