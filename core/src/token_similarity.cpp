#include <cms/token_similarity.hpp>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace cms {
namespace {

/// An identifier's text is erased, because a copy that renames every variable must still read as a copy;
/// everything else keeps its own spelling, so `for` never matches an identifier named `for_loop`.
auto canonical_text(const CodeToken& token) -> std::string {
  if (token.kind == CodeTokenKind::identifier) {
    return "i";
  }
  return token.text;
}

auto windows_of(const std::vector<CodeToken>& tokens, std::size_t window) -> std::unordered_set<std::size_t> {
  auto hashes = std::unordered_set<std::size_t>{};
  if (window == 0 || tokens.size() < window) {
    return hashes;
  }
  for (std::size_t start = 0; start + window <= tokens.size(); start++) {
    auto joined = std::string{};
    for (std::size_t index = start; index < start + window; index++) {
      joined += canonical_text(tokens[index]);
      joined += '\x1f';
    }
    hashes.insert(std::hash<std::string>{}(joined));
  }
  return hashes;
}

}  // namespace

auto compare_tokens(const std::vector<CodeToken>& left, const std::vector<CodeToken>& right,
                    std::size_t window) -> TokenSimilarity {
  const auto effective = window == 0 ? std::size_t{1} : window;
  const auto left_windows = windows_of(left, effective);
  const auto right_windows = windows_of(right, effective);
  const auto smaller = std::min(left_windows.size(), right_windows.size());
  auto shared = std::size_t{0};
  for (const auto& hash : left_windows) {
    if (right_windows.count(hash) != 0) {
      shared++;
    }
  }
  const auto share = smaller == 0 ? 0.0 : static_cast<double>(shared) / static_cast<double>(smaller);
  return TokenSimilarity{.window = effective, .smaller = smaller, .shared = shared, .share = share};
}

}  // namespace cms
