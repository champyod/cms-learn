#include <cms/gateway/sse.hpp>

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::gateway {
namespace {

bool is_valid_event_name(std::string_view name) {
  if (name.empty()) {
    return true;
  }
  for (const char character : name) {
    const bool is_alnum = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9');
    if (!is_alnum && character != '_' && character != '-') {
      return false;
    }
  }
  return true;
}

}  // namespace

std::string encode_sse(const SseEvent& event) {
  if (!is_valid_event_name(event.event)) {
    throw std::invalid_argument("invalid SSE event name");
  }
  std::string frame;
  if (!event.event.empty()) {
    frame += "event: ";
    frame += event.event;
    frame.push_back('\n');
  }
  if (!event.id.empty()) {
    if (event.id.find('\n') != std::string::npos || event.id.find('\r') != std::string::npos) {
      throw std::invalid_argument("invalid SSE event id");
    }
    frame += "id: ";
    frame += event.id;
    frame.push_back('\n');
  }
  std::string normalized;
  normalized.reserve(event.data.size());
  for (std::size_t index = 0; index < event.data.size(); ++index) {
    const char character = event.data[index];
    if (character == '\r') {
      normalized.push_back('\n');
      if (index + 1 < event.data.size() && event.data[index + 1] == '\n') {
        ++index;
      }
    } else {
      normalized.push_back(character);
    }
  }
  std::size_t start = 0;
  while (start <= normalized.size()) {
    const std::size_t end = normalized.find('\n', start);
    const std::string_view line =
        end == std::string::npos ? std::string_view(normalized).substr(start)
                                 : std::string_view(normalized).substr(start, end - start);
    frame += "data: ";
    frame += line;
    frame.push_back('\n');
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  frame.push_back('\n');
  return frame;
}

JudgeStreamHub::JudgeStreamHub(std::size_t per_session_limit, std::size_t total_limit,
                               std::int64_t ttl_ms, std::int64_t heartbeat_interval_ms,
                               std::size_t max_bytes)
    : per_session_limit_(per_session_limit),
      total_limit_(total_limit),
      max_bytes_(max_bytes),
      ttl_ms_(ttl_ms),
      heartbeat_interval_ms_(heartbeat_interval_ms) {}

JudgeStreamHub::~JudgeStreamHub() { shutdown(); }

void JudgeStreamHub::shutdown() {
  std::vector<std::shared_ptr<SseSink>> sinks;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [id, stream] : streams_) {
      static_cast<void>(id);
      if (stream.sink) {
        sinks.push_back(stream.sink);
      }
    }
    streams_.clear();
  }
  for (const auto& sink : sinks) {
    sink->close();
  }
}

Result<void> JudgeStreamHub::check_locked(const std::string& session_key,
                                          const std::string& topic) const {
  if (session_key.empty() || topic.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "stream requires session and topic"));
  }
  if (streams_.size() >= total_limit_) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "global stream cap reached; retry later"));
  }
  std::size_t session_count = 0;
  for (const auto& [id, stream] : streams_) {
    static_cast<void>(id);
    if (stream.session_key == session_key) {
      ++session_count;
    }
  }
  if (session_count >= per_session_limit_) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "session stream cap reached; close another stream"));
  }
  return {};
}

Result<void> JudgeStreamHub::check_subscription(const std::string& session_key,
                                                const std::string& topic,
                                                std::int64_t now_ms) const {
  static_cast<void>(now_ms);
  std::lock_guard<std::mutex> lock(mutex_);
  return check_locked(session_key, topic);
}

Result<std::uint64_t> JudgeStreamHub::subscribe(const std::string& session_key,
                                                const std::string& topic,
                                                std::shared_ptr<SseSink> sink,
                                                std::int64_t now_ms,
                                                std::int64_t after_seq) {
  if (!sink) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "stream requires a sink"));
  }
  std::lock_guard<std::mutex> lock(mutex_);
  auto allowed = check_locked(session_key, topic);
  if (!allowed.has_value()) {
    return std::unexpected(allowed.error());
  }
  const std::uint64_t stream_id = next_id_++;
  streams_.emplace(stream_id,
                   Stream{stream_id, session_key, topic, std::move(sink), now_ms + ttl_ms_,
                          now_ms + heartbeat_interval_ms_, 0, 0, false, {}, 0, false,
                          after_seq < 0 ? 0 : after_seq});
  return stream_id;
}

Result<std::uint64_t> JudgeStreamHub::reserve(const std::string& session_key,
                                              const std::string& topic, std::int64_t now_ms,
                                              std::int64_t after_seq) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto allowed = check_locked(session_key, topic);
  if (!allowed.has_value()) {
    return std::unexpected(allowed.error());
  }
  const std::uint64_t stream_id = next_id_++;
  streams_.emplace(stream_id, Stream{stream_id, session_key, topic, nullptr, now_ms + ttl_ms_,
                                     now_ms + heartbeat_interval_ms_, 0, 0, true, {}, 0, false,
                                     after_seq < 0 ? 0 : after_seq});
  return stream_id;
}

Result<std::uint64_t> JudgeStreamHub::attach(std::uint64_t reservation_id,
                                             const std::shared_ptr<SseSink>& sink,
                                             std::int64_t now_ms,
                                             std::string_view initial_frame) {
  if (!sink) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "stream requires a sink"));
  }
  bool failed = false;
  bool close_after = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = streams_.find(reservation_id);
    if (it == streams_.end() || !it->second.reserved) {
      return std::unexpected(Error::make(ErrorCode::not_found, "stream reservation not found"));
    }
    Stream& stream = it->second;
    if (stream.overflowed) {
      streams_.erase(it);
      return std::unexpected(
          Error::make(ErrorCode::conflict, "stream buffer overflowed before attach"));
    }
    if (!initial_frame.empty() && !sink->send(initial_frame)) {
      streams_.erase(it);
      failed = true;
    } else {
      stream.sink = sink;
      stream.reserved = false;
      stream.expires_at_ms = now_ms + ttl_ms_;
      stream.next_heartbeat_ms = now_ms + heartbeat_interval_ms_;
      for (const std::string& frame : stream.pending_frames) {
        if (!sink->send(frame)) {
          failed = true;
          break;
        }
        ++stream.events_sent;
        stream.bytes_sent += frame.size();
      }
      stream.pending_frames.clear();
      stream.pending_bytes = 0;
      close_after = stream.events_sent >= MAX_EVENTS_PER_STREAM;
      if (failed) {
        streams_.erase(it);
      }
    }
  }
  if (failed) {
    sink->close();
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "stream closed while flushing buffered events"));
  }
  if (close_after) {
    unsubscribe(reservation_id);
  }
  return reservation_id;
}

void JudgeStreamHub::release(std::uint64_t reservation_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = streams_.find(reservation_id);
  if (it != streams_.end() && it->second.reserved) {
    streams_.erase(it);
  }
}

void JudgeStreamHub::drop_locked(std::map<std::uint64_t, Stream>::iterator it, bool notify) {
  static_cast<void>(it);
  static_cast<void>(notify);
}

void JudgeStreamHub::unsubscribe(std::uint64_t stream_id) {
  std::shared_ptr<SseSink> sink;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = streams_.find(stream_id);
    if (it == streams_.end()) {
      return;
    }
    sink = std::move(it->second.sink);
    streams_.erase(it);
  }
  if (sink) {
    sink->close();
  }
}

void JudgeStreamHub::publish(const std::string& topic, const SseEvent& event) {
  const std::string frame = encode_sse(event);
  struct Target {
    std::uint64_t id;
    std::shared_ptr<SseSink> sink;
    bool close_after;
  };
  std::vector<Target> targets;
  std::vector<std::uint64_t> overflow;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [id, stream] : streams_) {
      if (stream.topic != topic) {
        continue;
      }
      if (event.seq > 0 && event.seq <= stream.last_seq) {
        continue;
      }
      if (stream.reserved) {
        if (stream.overflowed || stream.pending_frames.size() >= MAX_EVENTS_PER_STREAM ||
            stream.pending_bytes + frame.size() > max_bytes_) {
          stream.overflowed = true;
        } else {
          stream.pending_frames.push_back(frame);
          stream.pending_bytes += frame.size();
          if (event.seq > stream.last_seq) {
            stream.last_seq = event.seq;
          }
        }
        continue;
      }
      if (stream.events_sent >= MAX_EVENTS_PER_STREAM ||
          stream.bytes_sent + frame.size() > max_bytes_) {
        overflow.push_back(id);
        continue;
      }
      ++stream.events_sent;
      stream.bytes_sent += frame.size();
      if (event.seq > stream.last_seq) {
        stream.last_seq = event.seq;
      }
      const bool close_after = stream.events_sent >= MAX_EVENTS_PER_STREAM;
      targets.push_back(Target{id, stream.sink, close_after});
    }
  }
  for (const std::uint64_t id : overflow) {
    unsubscribe(id);
  }
  for (const Target& target : targets) {
    if (!target.sink) {
      continue;
    }
    const bool sent = target.sink->send(frame);
    if (!sent || target.close_after) {
      unsubscribe(target.id);
    }
  }
}

void JudgeStreamHub::tick(std::int64_t now_ms) {
  static constexpr std::string_view HEARTBEAT = ": keep-alive\n\n";
  std::vector<std::shared_ptr<SseSink>> expired;
  struct Beat {
    std::uint64_t id;
    std::shared_ptr<SseSink> sink;
  };
  std::vector<Beat> beats;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = streams_.begin(); it != streams_.end();) {
      if (it->second.expires_at_ms <= now_ms) {
        if (it->second.sink) {
          expired.push_back(it->second.sink);
        }
        it = streams_.erase(it);
        continue;
      }
      if (!it->second.reserved && it->second.next_heartbeat_ms <= now_ms) {
        it->second.next_heartbeat_ms = now_ms + heartbeat_interval_ms_;
        beats.push_back(Beat{it->first, it->second.sink});
      }
      ++it;
    }
  }
  for (const auto& sink : expired) {
    sink->close();
  }
  for (const Beat& beat : beats) {
    if (!beat.sink) {
      continue;
    }
    if (!beat.sink->send(HEARTBEAT)) {
      unsubscribe(beat.id);
    }
  }
}

std::size_t JudgeStreamHub::active_streams() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return streams_.size();
}

std::size_t JudgeStreamHub::topic_streams(const std::string& topic) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::size_t count = 0;
  for (const auto& [id, stream] : streams_) {
    static_cast<void>(id);
    if (stream.topic == topic) {
      ++count;
    }
  }
  return count;
}

std::size_t JudgeStreamHub::session_streams(const std::string& session_key) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::size_t count = 0;
  for (const auto& [id, stream] : streams_) {
    static_cast<void>(id);
    if (stream.session_key == session_key) {
      ++count;
    }
  }
  return count;
}

}  // namespace cms::gateway
