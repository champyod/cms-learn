#pragma once

#include <cstddef>

#include <cms/code_tokens.hpp>

namespace cms {

/// @brief How much of two programs' token streams coincide (ADR 0069).
///
/// The measure is the share of *k*-token windows one program has in common with the other, taken against the
/// shorter of the two, so a long submission padded around a copy does not dilute the finding.
struct TokenSimilarity {
  std::size_t window;        // the window size the score was measured at
  std::size_t smaller;       // the number of windows in the shorter program
  std::size_t shared;        // the windows both programs have
  double share;              // shared over smaller, zero when either program has no window
};

/// @brief Compares two token streams, erasing identifier text first.
/// @param left The first program's tokens.
/// @param right The second program's tokens.
/// @param window The number of tokens in one window; zero is treated as one.
/// @return The measure, always defined: two programs with nothing in common score a share of zero.
[[nodiscard]] auto compare_tokens(const std::vector<CodeToken>& left, const std::vector<CodeToken>& right,
                                  std::size_t window) -> TokenSimilarity;

}  // namespace cms
