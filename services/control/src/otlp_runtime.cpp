#include "otlp_runtime.hpp"

#include <chrono>
#include <cstdio>
#include <string>
#include <utility>

namespace cms::control {
namespace {

auto record_span(cms::obs::OtlpHttpExporter& exporter, std::string name, std::int64_t start_unix_ns,
                 std::int64_t end_unix_ns, bool ok) -> bool {
  auto trace = cms::obs::generate_trace_context();
  if (!trace) {
    return false;
  }
  cms::obs::SpanRecord span;
  span.name = std::move(name);
  span.trace_id = trace->trace_id;
  span.span_id = trace->span_id;
  span.start_unix_ns = start_unix_ns;
  span.end_unix_ns = end_unix_ns;
  span.ok = ok;
  return exporter.record_span(std::move(span));
}

}  // namespace

auto now_unix_nanos() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

auto build_otlp_exporter(std::string_view service_name)
    -> Result<std::shared_ptr<cms::obs::OtlpHttpExporter>> {
  auto config = cms::obs::OtlpExporterConfig::from_env(service_name);
  if (!config) {
    return std::unexpected(config.error());
  }
  if (!config->has_value()) {
    return std::shared_ptr<cms::obs::OtlpHttpExporter>{};
  }
  return std::make_shared<cms::obs::OtlpHttpExporter>(std::move(**config));
}

void record_startup_span(cms::obs::OtlpHttpExporter& exporter, std::string_view service_name) {
  const auto start = now_unix_nanos();
  const std::string name = std::string{service_name} + ".startup";
  static_cast<void>(record_span(exporter, name, start, now_unix_nanos(), true));
  exporter.record_request(name, 0.0, false);
}

void record_operation_span(cms::obs::OtlpHttpExporter& exporter, std::string_view name,
                           std::int64_t start_unix_ns, std::int64_t end_unix_ns, bool ok) {
  static_cast<void>(
      record_span(exporter, std::string{name}, start_unix_ns, end_unix_ns, ok));
  const double duration_ms =
      static_cast<double>(end_unix_ns - start_unix_ns) / 1'000'000.0;
  exporter.record_request(name, duration_ms < 0.0 ? 0.0 : duration_ms, !ok);
}

void log_otlp_stats(const cms::obs::OtlpHttpExporter& exporter, std::string_view service_name) {
  const auto stats = exporter.stats();
  std::fprintf(stderr,
               "%.*s: otlp exported_spans=%llu batches=%llu failures=%llu dropped=%llu\n",
               static_cast<int>(service_name.size()), service_name.data(),
               static_cast<unsigned long long>(stats.exported_spans),
               static_cast<unsigned long long>(stats.exported_batches),
               static_cast<unsigned long long>(stats.export_failures),
               static_cast<unsigned long long>(stats.dropped_spans));
}

}  // namespace cms::control
