#include <cms/generate/judge_client.hpp>

#include <chrono>
#include <string>
#include <utility>
#include <vector>

#include <cms/obs/observability.hpp>

#include "proto_wire.hpp"

namespace cms::generate {
namespace {

auto now_ms() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

auto encode_judge_probe(const JudgeProbeRequest& request) -> std::vector<std::uint8_t> {
  auto out = std::vector<std::uint8_t>{};
  wire_detail::append_string(out, 1, request.job_id);
  wire_detail::append_uint(out, 2, static_cast<std::uint64_t>(JUDGE_JOB_KIND_GENERATOR_PROBE));
  wire_detail::append_string(out, 4, request.run_id);
  auto ref = std::vector<std::uint8_t>{};
  wire_detail::append_string(ref, 1, request.task_id);
  if (request.task_version != 0) {
    wire_detail::append_uint(ref, 2, static_cast<std::uint64_t>(request.task_version));
  }
  if (!ref.empty()) {
    wire_detail::append_bytes(out, 5, ref);
  }
  wire_detail::append_string(out, 20, request.request_id);
  wire_detail::append_string(out, 21, request.traceparent);
  wire_detail::append_timestamp(out, 22, now_ms());
  return out;
}

}  // namespace

NatsJudgeClient::NatsJudgeClient(cms::bus::BusPublisher& publisher) : publisher_(publisher) {}

auto NatsJudgeClient::submit_generator_probe(const JudgeProbeRequest& request) -> Result<void> {
  if (request.job_id.empty() || request.task_id.empty() || request.task_version <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a judge probe names a job, a task and a positive task version"));
  }
  auto traceparent = request.traceparent;
  if (traceparent.empty()) {
    const auto context = cms::obs::generate_trace_context(true);
    if (!context) {
      return std::unexpected(context.error());
    }
    traceparent = context->format_traceparent();
  }
  const auto request_id = request.request_id.empty() ? request.job_id : request.request_id;
  const auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
      .msg_id = request.job_id,
      .traceparent = traceparent,
      .request_id = request_id,
      .proto_type = std::string{JUDGE_JOB_PROTO_TYPE}});
  if (!headers) {
    return std::unexpected(headers.error());
  }
  const auto payload = encode_judge_probe(request);
  return publisher_.publish(JUDGE_PROBE_SUBJECT,
                            std::span<const std::pair<std::string, std::string>>{*headers},
                            std::span<const std::uint8_t>{payload});
}

}  // namespace cms::generate
