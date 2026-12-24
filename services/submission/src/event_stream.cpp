#include <cms/submission/event_stream.hpp>

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::submission {
namespace {

auto event_kind_token(cms::judge::wire::JudgeEventKind kind) noexcept -> std::string_view {
  switch (kind) {
    case cms::judge::wire::JudgeEventKind::compiling:
      return "compiling";
    case cms::judge::wire::JudgeEventKind::compiled:
      return "compiled";
    case cms::judge::wire::JudgeEventKind::test_finished:
      return "test_finished";
    case cms::judge::wire::JudgeEventKind::subtask_finished:
      return "subtask_finished";
    case cms::judge::wire::JudgeEventKind::run_finished:
      return "run_finished";
    case cms::judge::wire::JudgeEventKind::system_failed:
      return "system_failed";
    case cms::judge::wire::JudgeEventKind::unspecified:
      return {};
  }
  return {};
}

auto append_json_string(std::string& out, std::string_view text) {
  out.push_back('"');
  for (const char ch : text) {
    const auto byte = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (byte < 0x20U) {
          constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                                    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
          const auto value = static_cast<unsigned int>(byte);
          out += "\\u00";
          out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
          out.push_back(HEX_DIGITS[value & 0x0FU]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  out.push_back('"');
}

auto append_double(std::string& out, double value) {
  if (!std::isfinite(value)) {
    out += "null";
    return;
  }
  auto buffer = std::array<char, 64>{};
  const auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  if (converted.ec == std::errc{}) {
    out.append(buffer.data(), static_cast<std::size_t>(converted.ptr - buffer.data()));
  } else {
    out += "null";
  }
}

auto append_field(std::string& out, bool& first, std::string_view name, std::string_view raw) {
  if (!first) {
    out.push_back(',');
  }
  first = false;
  append_json_string(out, name);
  out.push_back(':');
  out += raw;
}

auto append_string_field(std::string& out, bool& first, std::string_view name,
                         std::string_view value) {
  if (!first) {
    out.push_back(',');
  }
  first = false;
  append_json_string(out, name);
  out.push_back(':');
  append_json_string(out, value);
}

auto append_number_field(std::string& out, bool& first, std::string_view name, std::int64_t value) {
  append_field(out, first, name, std::to_string(value));
}

auto append_boolean_field(std::string& out, bool& first, std::string_view name, bool value) {
  append_field(out, first, name, value ? "true" : "false");
}

auto append_double_field(std::string& out, bool& first, std::string_view name, double value) {
  if (!first) {
    out.push_back(',');
  }
  first = false;
  append_json_string(out, name);
  out.push_back(':');
  append_double(out, value);
}

auto require_read_capability(const cms::authz::ActorContext& actor) -> Result<void> {
  if (!actor.effective_caps.has(cms::authz::Capability::submission_read)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "submission:read is required"));
  }
  return {};
}

auto is_privileged_kind(cms::authz::ActorKind kind) noexcept -> bool {
  return kind == cms::authz::ActorKind::admin || kind == cms::authz::ActorKind::service;
}

}  // namespace

auto sse_event_name(cms::judge::wire::JudgeEventKind kind) noexcept -> std::string_view {
  switch (kind) {
    case cms::judge::wire::JudgeEventKind::compiling:
      return "compiling";
    case cms::judge::wire::JudgeEventKind::compiled:
      return "compiled";
    case cms::judge::wire::JudgeEventKind::test_finished:
      return "test";
    case cms::judge::wire::JudgeEventKind::subtask_finished:
      return "subtask";
    case cms::judge::wire::JudgeEventKind::run_finished:
      return "run";
    case cms::judge::wire::JudgeEventKind::system_failed:
      return "system_failed";
    case cms::judge::wire::JudgeEventKind::unspecified:
      return {};
  }
  return {};
}

auto judge_event_to_sse_frame(const cms::judge::wire::JudgeEvent& event) -> SseFrame {
  auto capped = event;
  cms::judge::wire::apply_event_caps(capped);
  auto data = std::string{"{"};
  auto first = true;
  append_string_field(data, first, "job_id", capped.job_id);
  append_string_field(data, first, "submission_id", capped.submission_id);
  append_string_field(data, first, "run_id", capped.run_id);
  append_number_field(data, first, "event_seq", capped.event_seq);
  append_string_field(data, first, "event_kind", event_kind_token(capped.event_kind));
  append_number_field(data, first, "subtask_position", capped.subtask_position);
  append_number_field(data, first, "test_ordinal", capped.test_ordinal);
  append_string_field(data, first, "verdict", cms::judge::wire::verdict_token(capped.verdict));
  append_number_field(data, first, "time_ms", capped.time_ms);
  append_number_field(data, first, "memory_kb", capped.memory_kb);
  append_double_field(data, first, "score_fraction", capped.score_fraction);
  append_double_field(data, first, "total_score", capped.total_score);
  append_double_field(data, first, "max_score", capped.max_score);
  append_boolean_field(data, first, "short_circuited", capped.short_circuited);
  append_string_field(data, first, "message", capped.message);
  append_string_field(data, first, "compiler_output", capped.compiler_output);
  append_string_field(data, first, "sandbox_profile_version", capped.sandbox_profile_version);
  append_string_field(data, first, "cgroup_events_summary", capped.cgroup_events_summary);
  append_number_field(data, first, "occurred_at_ms", capped.occurred_at_epoch_ms);
  data.push_back('}');
  return SseFrame{
      .event = std::string{sse_event_name(capped.event_kind)},
      .id = capped.job_id + ":" + std::to_string(capped.event_seq),
      .data = std::move(data),
  };
}

SseBroker::SseBroker(SubmissionOwnerResolver& owners) noexcept : owners_(&owners) {}

auto SseBroker::subscribe(const cms::authz::ActorContext& actor, std::string job_id,
                          std::string submission_id, Listener listener)
    -> Result<std::uint64_t> {
  if (auto cap = require_read_capability(actor); !cap.has_value()) {
    return std::unexpected(cap.error());
  }
  if (auto valid = cms::judge::wire::validate_job_id(job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (submission_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "submission_id is empty"));
  }
  auto subscription = Subscription{
      .job_id = std::move(job_id),
      .submission_id = std::move(submission_id),
      .privileged = false,
      .principal_id = {},
      .listener = std::move(listener),
  };
  if (actor.kind == cms::authz::ActorKind::learner || actor.kind == cms::authz::ActorKind::teacher) {
    auto owner = owners_->owner_of(subscription.submission_id);
    if (!owner.has_value() || *owner != actor.principal_id) {
      return std::unexpected(Error::make(ErrorCode::permission_denied,
                                         "actor may subscribe only to their own submission"));
    }
    subscription.principal_id = actor.principal_id;
  } else if (is_privileged_kind(actor.kind)) {
    subscription.privileged = true;
  } else {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "actor kind may not subscribe to judge events"));
  }
  auto lock = std::lock_guard{mutex_};
  const auto id = next_subscription_++;
  subscriptions_.emplace(id, std::move(subscription));
  return id;
}

void SseBroker::unsubscribe(std::uint64_t subscription_id) {
  auto lock = std::lock_guard{mutex_};
  subscriptions_.erase(subscription_id);
}

auto SseBroker::publish(const cms::judge::wire::JudgeEvent& event) -> Result<std::size_t> {
  if (auto valid = cms::judge::wire::validate_job_id(event.job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  return publish_frame(event.job_id, event.submission_id, judge_event_to_sse_frame(event));
}

auto SseBroker::publish_frame(const std::string& job_id, const std::string& submission_id,
                              const SseFrame& frame) -> std::size_t {
  {
    auto lock = std::lock_guard{mutex_};
    if (subscriptions_.empty()) {
      return 0;
    }
  }
  auto owner = owners_->owner_of(submission_id);
  auto listeners = std::vector<Listener>{};
  {
    auto lock = std::lock_guard{mutex_};
    for (const auto& [id, subscription] : subscriptions_) {
      if (subscription.job_id != job_id) {
        continue;
      }
      const auto is_owner = owner.has_value() && subscription.principal_id == *owner;
      if (subscription.privileged || is_owner) {
        listeners.push_back(subscription.listener);
      }
    }
  }
  auto delivered = std::size_t{0};
  auto failures = std::uint64_t{0};
  for (const auto& listener : listeners) {
    if (!listener) {
      continue;
    }
    try {
      listener(frame);
      ++delivered;
    } catch (...) {
      ++failures;
    }
  }
  {
    auto lock = std::lock_guard{mutex_};
    delivered_frames_ += delivered;
    listener_failures_ += failures;
  }
  return delivered;
}

auto SseBroker::subscription_count() const -> std::size_t {
  auto lock = std::lock_guard{mutex_};
  return subscriptions_.size();
}

auto SseBroker::delivered_frames() const -> std::uint64_t {
  auto lock = std::lock_guard{mutex_};
  return delivered_frames_;
}

auto SseBroker::listener_failures() const -> std::uint64_t {
  auto lock = std::lock_guard{mutex_};
  return listener_failures_;
}

EventIngest::EventIngest(SseBroker& broker, DiagnosticsVisibility& diagnostics) noexcept
    : broker_(&broker), diagnostics_(&diagnostics) {}

auto EventIngest::ingest(const cms::authz::ActorContext& actor, std::string_view subject,
                         std::span<const std::byte> payload) -> Result<IngestOutcome> {
  if (auto cap = require_read_capability(actor); !cap.has_value()) {
    return std::unexpected(cap.error());
  }
  if (!is_privileged_kind(actor.kind)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "judge event ingestion requires a service or admin actor"));
  }
  auto parsed = cms::judge::wire::parse_judge_event_subject(subject);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (parsed->job_kind != cms::judge::wire::JudgeJobKind::submission) {
    return IngestOutcome{.ignored = true, .frame = {}, .delivered = 0, .event = {}};
  }
  auto event = cms::judge::wire::decode_judge_event(payload);
  if (!event.has_value()) {
    return std::unexpected(event.error());
  }
  if (event->job_id != parsed->job_id || event->job_kind != parsed->job_kind) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "judge event payload does not match its subject"));
  }
  if (event->event_kind == cms::judge::wire::JudgeEventKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge event kind is unspecified"));
  }
  if (event->event_seq > 0) {
    const auto found = last_sequence_.find(event->job_id);
    if (found != last_sequence_.end() && event->event_seq <= found->second) {
      return IngestOutcome{.ignored = true, .frame = {}, .delivered = 0, .event = {}};
    }
  }
  const auto exposure = diagnostics_->expose_full_test_diagnostics(event->submission_id);
  const auto visible = exposure.has_value() && *exposure;
  if (!visible) {
    if (event->event_kind == cms::judge::wire::JudgeEventKind::test_finished) {
      if (event->verdict == cms::judge::wire::Verdict::ok) {
        event->message.clear();
      } else {
        const auto key = std::pair{event->submission_id, event->subtask_position};
        if (failing_message_emitted_.contains(key)) {
          event->message.clear();
        } else {
          failing_message_emitted_.emplace(key, true);
        }
      }
    } else if (event->event_kind == cms::judge::wire::JudgeEventKind::subtask_finished ||
               event->event_kind == cms::judge::wire::JudgeEventKind::run_finished) {
      event->message.clear();
    }
  }
  auto delivered = broker_->publish(*event);
  if (!delivered.has_value()) {
    return std::unexpected(delivered.error());
  }
  if (event->event_seq > 0) {
    last_sequence_[event->job_id] = event->event_seq;
  }
  return IngestOutcome{
      .ignored = false,
      .frame = judge_event_to_sse_frame(*event),
      .delivered = *delivered,
      .event = *event,
  };
}

}  // namespace cms::submission
