#include <cms/judge/telemetry.hpp>

#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

auto make_exporter() -> cms::obs::OtlpHttpExporter {
  return cms::obs::OtlpHttpExporter{cms::obs::OtlpExporterConfig{
      .endpoint = "http://127.0.0.1:9",
      .service_name = "judge",
  }};
}

void test_job_span_and_red() {
  auto exporter = make_exporter();
  const auto span = cms::judge::telemetry::begin_job_span(&exporter, "");
  expect(span.trace_id.size() == 32 && span.span_id.size() == 16 &&
             span.parent_span_id.empty() && span.start_unix_ns > 0,
         "root job span generates trace and span ids");
  const auto before = cms::judge::telemetry::now_unix_ns();
  cms::judge::telemetry::finish_job_span(&exporter, span,
                                         cms::judge::telemetry::JUDGE_JOB_BROKER_OPERATION,
                                         true);
  const auto drained = exporter.span_queue().drain(4);
  expect(drained.size() == 1, "finish_job_span queues exactly one span");
  if (!drained.empty()) {
    expect(drained[0].name == "judge.job.broker" && drained[0].ok &&
               drained[0].trace_id == span.trace_id && drained[0].span_id == span.span_id &&
               drained[0].start_unix_ns >= span.start_unix_ns &&
               drained[0].end_unix_ns >= before,
           "span record carries job operation, trace ids, and timestamps");
  }
  const auto metrics = exporter.metrics().snapshot();
  expect(metrics.size() == 1 && metrics[0].operation == "judge.job.broker" &&
             metrics[0].requests == 1 && metrics[0].errors == 0 &&
             metrics[0].duration_count == 1,
         "RED metric records one successful job operation");
  const auto failed_span = cms::judge::telemetry::begin_job_span(&exporter, "");
  cms::judge::telemetry::finish_job_span(&exporter, failed_span,
                                         cms::judge::telemetry::JUDGE_JOB_RUNNER_OPERATION,
                                         false);
  const auto failed_spans = exporter.span_queue().drain(4);
  expect(failed_spans.size() == 1 && !failed_spans[0].ok,
         "failed job span is marked not ok");
  const auto failed_metrics = exporter.metrics().snapshot();
  auto saw_runner = false;
  for (const auto& item : failed_metrics) {
    if (item.operation == "judge.job.runner") {
      saw_runner = item.requests == 1 && item.errors == 1;
    }
  }
  expect(saw_runner, "failed job increments RED error counter");
}

void test_job_span_continues_traceparent() {
  auto exporter = make_exporter();
  constexpr std::string_view TRACEPARENT =
      "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
  const auto span = cms::judge::telemetry::begin_job_span(&exporter, TRACEPARENT);
  expect(span.trace_id == "4bf92f3577b34da6a3ce929d0e0e4736" &&
             span.parent_span_id == "00f067aa0ba902b7" && span.span_id.size() == 16 &&
             span.span_id != span.parent_span_id,
         "job span continues the job traceparent as a child span");
  const auto generated = cms::judge::telemetry::begin_job_span(&exporter, "malformed");
  expect(generated.trace_id.size() == 32 && generated.parent_span_id.empty(),
         "malformed traceparent starts a fresh root trace");
}

void test_job_span_without_exporter() {
  const auto span = cms::judge::telemetry::begin_job_span(nullptr, "");
  expect(span.trace_id.empty() && span.start_unix_ns > 0,
         "null exporter skips trace generation but keeps start time");
  cms::judge::telemetry::finish_job_span(nullptr, span,
                                         cms::judge::telemetry::JUDGE_JOB_SUBMISSION_OPERATION,
                                         true);
  expect(true, "finish_job_span is a no-op without an exporter");
}

}  // namespace

int main() {
  test_job_span_and_red();
  test_job_span_continues_traceparent();
  test_job_span_without_exporter();
  if (g_failures != 0) {
    std::cerr << g_failures << " telemetry test assertion(s) failed\n";
    return 1;
  }
  std::cout << "cms_judge_telemetry_tests: all checks passed\n";
  return 0;
}
