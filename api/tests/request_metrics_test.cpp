#include <cms/api/request_metrics.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace {

auto metric_value(const std::string& body, std::string_view name) -> double {
  auto rest = std::string_view{body};
  while (!rest.empty()) {
    const auto end = rest.find('\n');
    const auto line = rest.substr(0, end);
    const auto prefix = std::string{name} + " ";
    if (line.starts_with(prefix)) {
      return std::stod(std::string{line.substr(prefix.size())});
    }
    if (end == std::string_view::npos) {
      break;
    }
    rest.remove_prefix(end + 1);
  }
  return -1.0;
}

constexpr std::string_view REQUESTS = "cms_learn_http_requests_total";
constexpr std::string_view ERRORS = "cms_learn_http_request_errors_total";
constexpr std::string_view DURATION = "cms_learn_http_request_duration_seconds";

}  // namespace

TEST_CASE("a fresh process reports no request yet") {
  const auto metrics = cms::api::RequestMetrics{};
  const auto body = metrics.render();

  CHECK(metric_value(body, REQUESTS) == 0.0);
  CHECK(metric_value(body, ERRORS) == 0.0);
  CHECK(metric_value(body, std::string{DURATION} + "_count") == 0.0);
  CHECK(metric_value(body, std::string{DURATION} + "_bucket{le=\"+Inf\"}") == 0.0);
}

TEST_CASE("an answered request is counted once and timed") {
  auto metrics = cms::api::RequestMetrics{};
  metrics.observe(0.2, 200);

  const auto body = metrics.render();
  CHECK(metric_value(body, REQUESTS) == 1.0);
  CHECK(metric_value(body, std::string{DURATION} + "_count") == 1.0);
  CHECK(metric_value(body, std::string{DURATION} + "_sum") == 0.2);
}

TEST_CASE("a duration lands in its own bucket and every wider one") {
  auto metrics = cms::api::RequestMetrics{};
  metrics.observe(0.02, 200);

  const auto body = metrics.render();
  CHECK(metric_value(body, std::string{DURATION} + "_bucket{le=\"0.01\"}") == 0.0);
  CHECK(metric_value(body, std::string{DURATION} + "_bucket{le=\"0.05\"}") == 1.0);
  CHECK(metric_value(body, std::string{DURATION} + "_bucket{le=\"+Inf\"}") == 1.0);
}

TEST_CASE("only a server error counts toward the error rate") {
  auto metrics = cms::api::RequestMetrics{};
  metrics.observe(0.01, 404);
  CHECK(metric_value(metrics.render(), ERRORS) == 0.0);

  metrics.observe(0.01, 503);
  const auto body = metrics.render();
  CHECK(metric_value(body, ERRORS) == 1.0);
  CHECK(metric_value(body, REQUESTS) == 2.0);
}
