#pragma once

#include <atomic>
#include <condition_variable>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>

#include <cms/gateway/client_ip.hpp>
#include <cms/gateway/judge_bridge.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/gateway/sse.hpp>
#include <cms/gateway/worker_pool.hpp>

namespace trantor {
class EventLoop;
}

namespace cms::obs {
class OtlpHttpExporter;
}

namespace cms::gateway::server {

/// @brief Guards coroutine resumption so workers never queue work on a stopped Drogon loop.
struct ResumeGate {
  std::mutex mutex;
  trantor::EventLoop* loop{nullptr};
  bool active{true};
  std::uint64_t next_id{1};
  std::unordered_map<std::uint64_t, std::function<void()>> pending;
  std::vector<std::shared_ptr<void>> retired;

  void attach_loop(trantor::EventLoop* event_loop);
  [[nodiscard]] std::uint64_t add_pending(std::function<void()> cancel);
  void remove_pending(std::uint64_t id);
  void defer_dispose(std::shared_ptr<void> resource);
  void drain();
};

inline constexpr std::size_t DEFAULT_WORKER_THREADS = 8;
inline constexpr std::size_t DEFAULT_QUEUE_DEPTH = 64;
inline constexpr std::size_t CLIENT_MAX_BODY_BYTES = (2U * 1024U * 1024U) + 65536U;
inline constexpr std::int64_t DEFAULT_TICK_INTERVAL_MS = 1000;

/// @brief HTTP-layer options passed by the process entry point.
struct DrogonGatewayOptions {
  std::size_t worker_threads{DEFAULT_WORKER_THREADS};
  std::size_t read_worker_threads{0};
  std::size_t write_worker_threads{0};
  std::size_t read_queue_capacity{DEFAULT_QUEUE_DEPTH};
  std::size_t write_queue_capacity{DEFAULT_QUEUE_DEPTH};
  TrustedProxies trusted_proxies{TrustedProxies::defaults()};
  std::int64_t tick_interval_ms{DEFAULT_TICK_INTERVAL_MS};
  cms::obs::OtlpHttpExporter* exporter{nullptr};
};

/// @brief Adapts the transport-neutral router and SSE hub to Drogon HTTP.
class DrogonGateway {
 public:
  DrogonGateway(GatewayRouter& router, JudgeStreamHub& hub, std::string static_root,
                JudgeEventBridge* judge_bridge = nullptr, DrogonGatewayOptions options = {});
  ~DrogonGateway();
  DrogonGateway(const DrogonGateway&) = delete;
  DrogonGateway& operator=(const DrogonGateway&) = delete;

  /// @brief Registers the catch-all HTTP handler and starts the dedicated tick thread.
  void register_routes(drogon::HttpAppFramework& app);

  /// @brief Stops accepting work, cancels in-flight calls, stops the ticker and closes streams.
  void shutdown();

  /// @brief Converts a router response to a Drogon response.
  [[nodiscard]] static drogon::HttpResponsePtr to_http_response(const Response& response);

  /// @brief Worker pool size configured for blocking backend calls.
  [[nodiscard]] std::size_t worker_threads() const {
    return read_pool_->size() + write_pool_->size();
  }

  /// @brief Read and write pool sizes configured for bounded dispatch.
  [[nodiscard]] std::size_t read_worker_threads() const { return read_pool_->size(); }
  [[nodiscard]] std::size_t write_worker_threads() const { return write_pool_->size(); }

  /// @brief Number of completed maintenance ticks since start.
  [[nodiscard]] std::uint64_t tick_count() const noexcept { return tick_count_.load(); }

 private:
  drogon::Task<drogon::HttpResponsePtr> handle_http(const drogon::HttpRequestPtr& request);
  drogon::Task<drogon::HttpResponsePtr> dispatch_http(const drogon::HttpRequestPtr& request);
  [[nodiscard]] drogon::HttpResponsePtr handle_static(const drogon::HttpRequestPtr& request) const;
  [[nodiscard]] drogon::HttpResponsePtr stream_response(const Response& response,
                                                        std::uint64_t reservation_id);
  [[nodiscard]] static std::string read_static_file(const std::string& path,
                                                    std::size_t max_bytes);
  void tick_once();
  void tick_loop();

  GatewayRouter& router_;
  JudgeStreamHub& hub_;
  std::string static_root_;
  JudgeEventBridge* bridge_{nullptr};
  TrustedProxies trusted_proxies_;
  std::shared_ptr<ResumeGate> gate_;
  std::unique_ptr<WorkerPool> read_pool_;
  std::unique_ptr<WorkerPool> write_pool_;
  std::thread tick_thread_;
  std::mutex tick_mutex_;
  std::condition_variable tick_cv_;
  bool tick_started_{false};
  bool tick_stop_{false};
  std::int64_t tick_interval_ms_{DEFAULT_TICK_INTERVAL_MS};
  std::atomic<bool> shutting_down_{false};
  std::atomic<std::uint64_t> tick_count_{0};
  cms::obs::OtlpHttpExporter* exporter_{nullptr};
};

}  // namespace cms::gateway::server
