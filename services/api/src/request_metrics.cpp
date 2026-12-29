#include <cms/api/request_metrics.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>

namespace cms::api {

namespace {

constexpr std::array<std::string_view, RequestMetrics::DURATION_BUCKETS.size() + 1>
    DURATION_LABELS{"0.01", "0.05", "0.1", "0.5", "1", "5", "+Inf"};
constexpr double MICROS_PER_SECOND = 1'000'000.0;

}  // namespace

auto RequestMetrics::is_server_error(int status) -> bool { return status >= 500; }

auto RequestMetrics::observe(double seconds, int status) -> void {
  requests_.fetch_add(1);
  if (is_server_error(status)) {
    errors_.fetch_add(1);
  }
  const auto elapsed = seconds < 0.0 ? 0.0 : seconds;
  duration_micros_.fetch_add(static_cast<std::uint64_t>(elapsed * MICROS_PER_SECOND));
  // A histogram bucket is cumulative: an observation belongs to its own bound and every wider one.
  auto first = DURATION_BUCKETS.size();
  for (auto index = std::size_t{0}; index < DURATION_BUCKETS.size(); ++index) {
    if (elapsed <= DURATION_BUCKETS[index]) {
      first = index;
      break;
    }
  }
  for (auto index = first; index < buckets_.size(); ++index) {
    buckets_[index].fetch_add(1);
  }
}

auto RequestMetrics::render() const -> std::string {
  auto body = std::string{};
  body += "# HELP cms_learn_http_requests_total Requests this process answered.\n";
  body += "# TYPE cms_learn_http_requests_total counter\n";
  body += "cms_learn_http_requests_total " + std::to_string(requests_.load()) + "\n";
  body += "# HELP cms_learn_http_request_errors_total Requests answered with a server error.\n";
  body += "# TYPE cms_learn_http_request_errors_total counter\n";
  body += "cms_learn_http_request_errors_total " + std::to_string(errors_.load()) + "\n";
  body += "# HELP cms_learn_http_request_duration_seconds Time taken to answer a request.\n";
  body += "# TYPE cms_learn_http_request_duration_seconds histogram\n";
  for (auto index = std::size_t{0}; index < buckets_.size(); ++index) {
    body += "cms_learn_http_request_duration_seconds_bucket{le=\"" +
            std::string{DURATION_LABELS[index]} + "\"} " +
            std::to_string(buckets_[index].load()) + "\n";
  }
  const auto total_seconds = static_cast<double>(duration_micros_.load()) / MICROS_PER_SECOND;
  body += "cms_learn_http_request_duration_seconds_sum " + std::format("{:.6f}", total_seconds) +
          "\n";
  body += "cms_learn_http_request_duration_seconds_count " + std::to_string(requests_.load()) +
          "\n";
  return body;
}

}  // namespace cms::api
