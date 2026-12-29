#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

#include <cms/obs/observability.hpp>

namespace cms::judge::telemetry {

inline constexpr std::string_view JUDGE_JOB_SUBMISSION_OPERATION = "judge.job.submission";
inline constexpr std::string_view JUDGE_JOB_BROKER_OPERATION = "judge.job.broker";
inline constexpr std::string_view JUDGE_JOB_RUNNER_OPERATION = "judge.job.runner";

/// @brief One in-flight judge job span correlated to its request trace when available.
struct JobSpan {
  std::string trace_id;
  std::string span_id;
  std::string parent_span_id;
  std::int64_t start_unix_ns{0};
};

/// @brief Current wall-clock time in Unix nanoseconds.
[[nodiscard]] inline auto now_unix_ns() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/// @brief Starts a job span, continuing @p traceparent when valid or generating a root trace.
[[nodiscard]] inline auto begin_job_span(cms::obs::OtlpHttpExporter* exporter,
                                         std::string_view traceparent) -> JobSpan {
  auto span = JobSpan{};
  span.start_unix_ns = now_unix_ns();
  if (exporter == nullptr) {
    return span;
  }
  auto generated = cms::obs::generate_trace_context(true);
  if (!generated.has_value()) {
    return span;
  }
  span.trace_id = generated->trace_id;
  span.span_id = generated->span_id;
  if (auto parent = cms::obs::parse_traceparent(traceparent); parent.has_value()) {
    span.trace_id = parent->trace_id;
    span.parent_span_id = parent->span_id;
  }
  return span;
}

/// @brief Records one job span and its RED sample when an exporter is configured.
inline void finish_job_span(cms::obs::OtlpHttpExporter* exporter, const JobSpan& span,
                            std::string_view operation, bool ok) {
  if (exporter == nullptr) {
    return;
  }
  const auto end_unix_ns = now_unix_ns();
  const auto duration_unix_ns = std::max<std::int64_t>(0, end_unix_ns - span.start_unix_ns);
  const auto duration_ms = static_cast<double>(duration_unix_ns) / 1'000'000.0;
  static_cast<void>(exporter->record_span(cms::obs::SpanRecord{
      .name = std::string{operation},
      .trace_id = span.trace_id,
      .span_id = span.span_id,
      .parent_span_id = span.parent_span_id,
      .start_unix_ns = span.start_unix_ns,
      .end_unix_ns = end_unix_ns,
      .ok = ok,
  }));
  exporter->record_request(operation, duration_ms, !ok);
}

}  // namespace cms::judge::telemetry
