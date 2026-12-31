#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::gateway {

inline constexpr std::size_t MAX_STREAMS_PER_SESSION = 4;
inline constexpr std::size_t MAX_TOTAL_STREAMS = 256;
inline constexpr std::size_t MAX_EVENTS_PER_STREAM = 4096;
inline constexpr std::size_t MAX_STREAM_BYTES = 1048576;
inline constexpr std::int64_t STREAM_TTL_MS = 300000;
inline constexpr std::int64_t HEARTBEAT_INTERVAL_MS = 20000;

/// @brief One Server-Sent Event frame.
struct SseEvent {
  std::string event;
  std::string data;
  std::string id;
  std::int64_t seq{0};
};

/// @brief Encodes an event as an SSE frame.
[[nodiscard]] std::string encode_sse(const SseEvent& event);

/// @brief The receiving end of one SSE stream.
class SseSink {
 public:
  virtual ~SseSink() = default;
  virtual bool send(std::string_view frame) = 0;
  virtual void close() = 0;
};

/// @brief Fans judge progress events to open browser streams under per-session and total caps.
class JudgeStreamHub {
 public:
  explicit JudgeStreamHub(std::size_t per_session_limit = MAX_STREAMS_PER_SESSION,
                          std::size_t total_limit = MAX_TOTAL_STREAMS,
                          std::int64_t ttl_ms = STREAM_TTL_MS,
                          std::int64_t heartbeat_interval_ms = HEARTBEAT_INTERVAL_MS,
                          std::size_t max_bytes = MAX_STREAM_BYTES);
  ~JudgeStreamHub();

  /// @brief Checks capacity without opening a stream.
  [[nodiscard]] Result<void> check_subscription(const std::string& session_key,
                                                const std::string& topic,
                                                std::int64_t now_ms) const;

  /// @brief Reserves a stream slot and per-viewer cursor before HTTP headers are sent.
  [[nodiscard]] Result<std::uint64_t> reserve(const std::string& session_key,
                                              const std::string& topic, std::int64_t now_ms,
                                              std::int64_t after_seq = 0);

  /// @brief Attaches a sink to a reservation created by reserve().
  [[nodiscard]] Result<std::uint64_t> attach(std::uint64_t reservation_id,
                                             const std::shared_ptr<SseSink>& sink,
                                             std::int64_t now_ms,
                                             std::string_view initial_frame = {});

  /// @brief Releases a reservation that never attached a sink.
  void release(std::uint64_t reservation_id);

  /// @brief Attaches a sink to a topic; fails when either stream cap is reached.
  Result<std::uint64_t> subscribe(const std::string& session_key, const std::string& topic,
                                  std::shared_ptr<SseSink> sink, std::int64_t now_ms,
                                  std::int64_t after_seq = 0);

  /// @brief Detaches and closes one stream.
  void unsubscribe(std::uint64_t stream_id);

  /// @brief Delivers one event to every stream on the topic.
  void publish(const std::string& topic, const SseEvent& event);

  /// @brief Closes streams whose lifetime has elapsed.
  void tick(std::int64_t now_ms);

  /// @brief Closes every stream and clears reservations during shutdown.
  void shutdown();

  /// @brief Number of streams currently attached.
  [[nodiscard]] std::size_t active_streams() const;

  /// @brief Number of streams attached for one session key.
  [[nodiscard]] std::size_t session_streams(const std::string& session_key) const;

  /// @brief Number of reserved or attached streams for one topic.
  [[nodiscard]] std::size_t topic_streams(const std::string& topic) const;

 private:
  struct Stream {
    std::uint64_t id{0};
    std::string session_key;
    std::string topic;
    std::shared_ptr<SseSink> sink;
    std::int64_t expires_at_ms{0};
    std::int64_t next_heartbeat_ms{0};
    std::size_t events_sent{0};
    std::size_t bytes_sent{0};
    bool reserved{false};
    std::vector<std::string> pending_frames;
    std::size_t pending_bytes{0};
    bool overflowed{false};
    std::int64_t last_seq{0};
  };
  [[nodiscard]] Result<void> check_locked(const std::string& session_key,
                                          const std::string& topic) const;
  void drop_locked(std::map<std::uint64_t, Stream>::iterator it, bool notify);

  mutable std::mutex mutex_;
  std::map<std::uint64_t, Stream> streams_;
  std::uint64_t next_id_{1};
  std::size_t per_session_limit_;
  std::size_t total_limit_;
  std::size_t max_bytes_;
  std::int64_t ttl_ms_;
  std::int64_t heartbeat_interval_ms_;
};

}  // namespace cms::gateway
