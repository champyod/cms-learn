#include <catch2/catch_test_macros.hpp>

#include <string>

#include "cms/code_tokens.hpp"
#include "cms/token_similarity.hpp"

namespace {

constexpr std::string_view ORIGINAL = R"(
#include <iostream>
int main() { int total = 0; int count = 0; std::cin >> count;
  for (int step = 0; step < count; step++) { int value = 0; std::cin >> value; total += value; }
  std::cout << total << '\n'; }
)";

/// The same program with every name changed and every space moved: what a copy looks like after a student
/// renames things, which is the case the erasure exists for.
constexpr std::string_view RENAMED = R"(
#include <iostream>
int main(){int sum=0;int n=0;std::cin>>n;
for(int k=0;k<n;k++){int item=0;std::cin>>item;sum+=item;}
std::cout<<sum<<'\n';}
)";

/// The same task solved honestly the other way: the closed form instead of the loop.
constexpr std::string_view HONEST_TWIN = R"(
#include <iostream>
int main() { long long count = 0; std::cin >> count; long long total = 0;
  for (long long index = 0; index < count; index++) { long long value = 0; std::cin >> value; total += value; }
  if (total < 0) { total = -total; }
  std::cout << total * 2 << '\n'; }
)";

auto share_of(std::string_view left, std::string_view right, std::size_t window) -> double {
  return cms::compare_tokens(cms::tokenize_cpp(left), cms::tokenize_cpp(right), window).share;
}

}  // namespace

TEST_CASE("a program compared with itself shares every window", "[token_similarity]") {
  const auto score = cms::compare_tokens(cms::tokenize_cpp(ORIGINAL), cms::tokenize_cpp(ORIGINAL), 8);
  REQUIRE(score.smaller > 0);
  REQUIRE(score.shared == score.smaller);
  REQUIRE(score.share == 1.0);
}

TEST_CASE("a copy with renamed identifiers still reads as a copy", "[token_similarity]") {
  REQUIRE(share_of(ORIGINAL, RENAMED, 8) > 0.9);
}

TEST_CASE("an honest program on the same task does not read as a copy", "[token_similarity]") {
  REQUIRE(share_of(ORIGINAL, HONEST_TWIN, 8) < 0.35);
}

TEST_CASE("the threshold separates the two, which is what the corpus proves", "[token_similarity]") {
  const auto copy = share_of(ORIGINAL, RENAMED, 8);
  const auto honest = share_of(ORIGINAL, HONEST_TWIN, 8);
  REQUIRE(copy > honest);
  REQUIRE(copy - honest > 0.5);
}

TEST_CASE("two programs with nothing in common score zero, and an empty one scores nothing", "[token_similarity]") {
  REQUIRE(share_of("int main() { return 0; }", "", 8) == 0.0);
  REQUIRE(share_of("", "", 8) == 0.0);
  const auto tiny = cms::compare_tokens(cms::tokenize_cpp("a"), cms::tokenize_cpp("b"), 8);
  REQUIRE(tiny.smaller == 0);
  REQUIRE(tiny.share == 0.0);
}

TEST_CASE("the window size is what separates a copy from a coincidence", "[token_similarity]") {
  const auto wide = share_of(ORIGINAL, HONEST_TWIN, 8);
  const auto narrow = share_of(ORIGINAL, HONEST_TWIN, 3);
  // A three-token window matches on any shared fragment — `int i = 0` alone — so shrinking the window
  // raises the honest score. That is why the size is a decision the corpus records rather than a default.
  REQUIRE(narrow > wide);
  REQUIRE(share_of(ORIGINAL, RENAMED, 8) > narrow);
}
