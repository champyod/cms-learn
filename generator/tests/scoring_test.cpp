#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <cms/generate/scoring.hpp>

namespace {

/// The weights the shipped table carries, so these cases pin what content/scoring.json decides.
auto shipped_weights() -> std::map<std::string, std::int32_t> {
  return {{"2^n", 1}, {"n^3", 2}, {"n^2 log n", 3}, {"n^2", 4},  {"n log^2 n", 5},
          {"n sqrt n", 6}, {"n log n", 7}, {"n", 8}, {"log n", 9}, {"1", 10}};
}

}  // namespace

TEST_CASE("the cheapest method over one group earns the whole task", "[generate]") {
  const auto points = cms::generate::derive_points({"n"}, shipped_weights());
  REQUIRE(points.has_value());
  CHECK(*points == std::vector<std::int32_t>{100});
}

TEST_CASE("every shipped class earns the whole task when it is the only group", "[generate]") {
  for (const auto& entry : shipped_weights()) {
    const auto points = cms::generate::derive_points({entry.first}, shipped_weights());
    REQUIRE(points.has_value());
    CHECK(*points == std::vector<std::int32_t>{100});
  }
}

TEST_CASE("a weak method earns very little and the strong one earns the rest", "[generate]") {
  const auto points = cms::generate::derive_points({"2^n", "n"}, shipped_weights());
  REQUIRE(points.has_value());
  CHECK(*points == (std::vector<std::int32_t>{11, 89}));
}

TEST_CASE("a middle method stays below half while the strong one passes it", "[generate]") {
  const auto points = cms::generate::derive_points({"2^n", "n^2", "n"}, shipped_weights());
  REQUIRE(points.has_value());
  // Cumulative: 8 for the weakest, 39 after the middle one, 100 after the strong one.
  CHECK(*points == (std::vector<std::int32_t>{8, 31, 61}));
  CHECK((*points)[0] + (*points)[1] < 50);
  CHECK((*points)[0] + (*points)[1] + (*points)[2] == 100);
}

TEST_CASE("the points always add up to the whole score", "[generate]") {
  const auto points = cms::generate::derive_points({"2^n", "n^2", "n log n", "n"}, shipped_weights());
  REQUIRE(points.has_value());
  CHECK(*points == (std::vector<std::int32_t>{5, 20, 35, 40}));
  auto total = std::int32_t{0};
  for (const auto value : *points) {
    total += value;
  }
  CHECK(total == 100);
}

TEST_CASE("a class the table does not carry is refused by name", "[generate]") {
  const auto points = cms::generate::derive_points({"n log n log n"}, shipped_weights());
  REQUIRE(!points.has_value());
  CHECK(points.error().message.find("n log n log n") != std::string::npos);
  CHECK(points.error().message.find("content/scoring.json") != std::string::npos);
}

TEST_CASE("a class with no weight is refused rather than scored as nothing", "[generate]") {
  auto weights = shipped_weights();
  weights["n"] = 0;
  const auto points = cms::generate::derive_points({"2^n", "n"}, weights);
  REQUIRE(!points.has_value());
  CHECK(points.error().message.find("must be worth something") != std::string::npos);
}

TEST_CASE("no groups means no points rather than a whole score shared by nobody", "[generate]") {
  const auto points = cms::generate::derive_points({}, shipped_weights());
  REQUIRE(points.has_value());
  CHECK(points->empty());
}
