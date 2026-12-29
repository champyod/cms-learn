#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

namespace cms::api {

/// @brief Counts every answered request, how long answering it took, and the ones that failed.
class RequestMetrics {
 public:
  static constexpr std::array<double, 6> DURATION_BUCKETS{0.01, 0.05, 0.1, 0.5, 1.0, 5.0};

  /// @brief Records one answered request, its duration in seconds and the HTTP @p status it carried.
  auto observe(double seconds, int status) -> void;

  /// @brief The Prometheus text exposing the counters and the duration histogram.
  [[nodiscard]] auto render() const -> std::string;

  /// @brief Whether @p status is a server error, which is what the error rate counts.
  [[nodiscard]] static auto is_server_error(int status) -> bool;

 private:
  std::array<std::atomic<std::uint64_t>, DURATION_BUCKETS.size() + 1> buckets_{};
  std::atomic<std::uint64_t> requests_{0};
  std::atomic<std::uint64_t> errors_{0};
  std::atomic<std::uint64_t> duration_micros_{0};
};

}  // namespace cms::api
