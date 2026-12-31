#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

#include <cms/error.hpp>
#include <cms/obs/observability.hpp>

namespace cms::control {

/// @brief Builds the OTLP exporter when OTEL_EXPORTER_OTLP_ENDPOINT is set; null when unset.
/// @param service_name Resource service name for spans and metrics.
/// @return Exporter or null, or invalid_argument when the endpoint is set but malformed.
[[nodiscard]] auto build_otlp_exporter(std::string_view service_name)
    -> Result<std::shared_ptr<cms::obs::OtlpHttpExporter>>;

/// @brief Records one startup span and RED sample through the exporter.
void record_startup_span(cms::obs::OtlpHttpExporter& exporter, std::string_view service_name);

/// @brief Records one measured operation span and RED sample.
void record_operation_span(cms::obs::OtlpHttpExporter& exporter, std::string_view name,
                           std::int64_t start_unix_ns, std::int64_t end_unix_ns, bool ok);

/// @brief Current Unix time in nanoseconds.
[[nodiscard]] auto now_unix_nanos() -> std::int64_t;

/// @brief Writes the exporter counters to stderr after stop().
void log_otlp_stats(const cms::obs::OtlpHttpExporter& exporter, std::string_view service_name);

}  // namespace cms::control
