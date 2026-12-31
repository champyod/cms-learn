#include "drogon_gateway.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <coroutine>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <trantor/net/EventLoop.h>

#include <cms/gateway/api.hpp>
#include <cms/gateway/csp.hpp>
#include <cms/gateway/url.hpp>
#include <cms/obs/observability.hpp>

#include "routes_internal.hpp"

namespace cms::gateway::server {

void ResumeGate::attach_loop(trantor::EventLoop* event_loop) {
  std::lock_guard<std::mutex> lock(mutex);
  loop = event_loop;
}

std::uint64_t ResumeGate::add_pending(std::function<void()> cancel) {
  std::lock_guard<std::mutex> lock(mutex);
  if (!active) {
    return 0;
  }
  const std::uint64_t id = next_id++;
  pending.emplace(id, std::move(cancel));
  return id;
}

void ResumeGate::remove_pending(std::uint64_t id) {
  std::lock_guard<std::mutex> lock(mutex);
  pending.erase(id);
}

void ResumeGate::defer_dispose(std::shared_ptr<void> resource) {
  std::lock_guard<std::mutex> lock(mutex);
  if (active && loop != nullptr && loop->isRunning()) {
    loop->queueInLoop([resource = std::move(resource)]() mutable { resource.reset(); });
    return;
  }
  retired.push_back(std::move(resource));
}

void ResumeGate::drain() {
  constexpr std::int64_t DRAIN_TIMEOUT_MS = 500;
  trantor::EventLoop* event_loop = nullptr;
  std::unordered_map<std::uint64_t, std::function<void()>> callbacks;
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (!active) {
      return;
    }
    active = false;
    event_loop = loop;
    callbacks.swap(pending);
  }
  if (event_loop == nullptr || !event_loop->isRunning()) {
    return;
  }
  auto done = std::make_shared<std::promise<void>>();
  auto completed = done->get_future();
  event_loop->queueInLoop([callbacks = std::move(callbacks), done]() mutable {
    for (auto& [id, cancel] : callbacks) {
      static_cast<void>(id);
      if (cancel) {
        cancel();
      }
    }
    done->set_value();
  });
  static_cast<void>(completed.wait_for(std::chrono::milliseconds(DRAIN_TIMEOUT_MS)));
}

namespace {

constexpr std::size_t MAX_STATIC_BYTES = 8U * 1024U * 1024U;

struct GatewayShutdownError : std::runtime_error {
  GatewayShutdownError() : std::runtime_error("gateway is shutting down") {}
};

struct GatewaySaturatedError : std::runtime_error {
  GatewaySaturatedError() : std::runtime_error("gateway worker queue is full") {}
};

template <class T>
class OffloadedCall {
 public:
  using Work = std::function<Task<T>()>;

  struct State {
    std::mutex mutex;
    std::optional<T> result;
    std::exception_ptr exception;
    bool completed{false};
    bool resumed{false};
    std::uint64_t pending_id{0};
    std::coroutine_handle<> handle{};
  };

  OffloadedCall(WorkerPool& pool, std::shared_ptr<ResumeGate> gate, Work work)
      : pool_(&pool),
        gate_(std::move(gate)),
        work_(std::move(work)),
        state_(std::make_shared<State>()),
        token_(std::make_shared<CancelToken>()) {}

  bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> handle) {
    auto state = state_;
    state->handle = handle;
    auto gate = gate_;
    const std::uint64_t pending_id = gate->add_pending([state]() { cancel_state(state); });
    if (pending_id == 0) {
      state->completed = true;
      state->resumed = true;
      state->exception = std::make_exception_ptr(GatewayShutdownError{});
      return false;
    }
    state->pending_id = pending_id;
    auto token = token_;
    const bool submitted = pool_->submit(
        [state, gate, work = std::move(work_)]() mutable {
          std::shared_ptr<Task<T>> task;
          try {
            task = std::make_shared<Task<T>>(work());
          } catch (...) {
            finish(state, gate, std::nullopt, std::current_exception());
            return;
          }
          std::weak_ptr<State> weak = state;
          task->start([weak, gate, task]() {
            auto locked = weak.lock();
            if (!locked) {
              gate->defer_dispose(task);
              return;
            }
            std::optional<T> value;
            std::exception_ptr failure;
            try {
              value.emplace(task->take_result());
            } catch (...) {
              failure = std::current_exception();
            }
            finish(locked, gate, std::move(value), failure);
            gate->defer_dispose(task);
          });
        },
        std::move(token));
    if (!submitted) {
      state->completed = true;
      state->resumed = true;
      state->exception = std::make_exception_ptr(GatewaySaturatedError{});
      {
        std::lock_guard<std::mutex> gate_lock(gate->mutex);
        gate->pending.erase(pending_id);
      }
      return false;
    }
    return true;
  }

  T await_resume() {
    if (state_->exception) {
      std::rethrow_exception(state_->exception);
    }
    return std::move(*state_->result);
  }

 private:
  static void finish(const std::shared_ptr<State>& state,
                     const std::shared_ptr<ResumeGate>& gate, std::optional<T> value,
                     std::exception_ptr failure) {
    std::coroutine_handle<> target{};
    {
      std::lock_guard<std::mutex> state_lock(state->mutex);
      if (!state->completed) {
        state->completed = true;
        if (value.has_value()) {
          state->result.emplace(std::move(*value));
        } else {
          state->exception = std::move(failure);
        }
        std::lock_guard<std::mutex> gate_lock(gate->mutex);
        gate->pending.erase(state->pending_id);
        if (gate->active && gate->loop != nullptr && gate->loop->isRunning()) {
          state->resumed = true;
          target = state->handle;
          gate->loop->queueInLoop([target]() { target.resume(); });
        }
      }
    }
  }

  static void cancel_state(const std::shared_ptr<State>& state) {
    std::coroutine_handle<> target{};
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (state->resumed) {
        return;
      }
      state->resumed = true;
      if (!state->completed) {
        state->completed = true;
        state->exception = std::make_exception_ptr(GatewayShutdownError{});
      }
      target = state->handle;
    }
    if (target) {
      target.resume();
    }
  }

  WorkerPool* pool_;
  std::shared_ptr<ResumeGate> gate_;
  Work work_;
  std::shared_ptr<State> state_;
  std::shared_ptr<CancelToken> token_;
};

std::string ascii_lower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char character : text) {
    out.push_back(character >= 'A' && character <= 'Z'
                      ? static_cast<char>(character - 'A' + 'a')
                      : character);
  }
  return out;
}

std::string forwarded_for_value(const std::vector<Header>& headers) {
  for (const Header& header : headers) {
    if (ascii_lower(header.name) == "x-forwarded-for") {
      return header.value;
    }
  }
  return {};
}

std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string content_type_for(std::string_view path) {
  if (path.ends_with(".css")) {
    return "text/css; charset=utf-8";
  }
  if (path.ends_with(".js")) {
    return "text/javascript; charset=utf-8";
  }
  if (path.ends_with(".svg")) {
    return "image/svg+xml";
  }
  if (path.ends_with(".png")) {
    return "image/png";
  }
  if (path.ends_with(".ico")) {
    return "image/x-icon";
  }
  if (path.ends_with(".ttf")) {
    return "font/ttf";
  }
  if (path.ends_with(".txt")) {
    return "text/plain; charset=utf-8";
  }
  return {};
}

bool is_safe_static_path(std::string_view relative) {
  if (relative.empty() || relative.front() == '/' || relative.find('\\') != std::string_view::npos ||
      relative.find('\0') != std::string_view::npos || relative.find("..") != std::string_view::npos) {
    return false;
  }
  return std::all_of(relative.begin(), relative.end(), [](char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '/' || character == '-' ||
           character == '_' || character == '.';
  });
}

void add_checked_header(drogon::HttpResponse& response, const std::string& name,
                        const std::string& value) {
  if (is_safe_header_name(name) && is_safe_header_value(value)) {
    response.addHeader(name, value);
  }
}

std::string trim_spaces(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
    text.remove_suffix(1);
  }
  return std::string(text);
}

bool parse_set_cookie(std::string_view value, drogon::Cookie& cookie) {
  const std::size_t semicolon = value.find(';');
  const std::string_view pair =
      semicolon == std::string_view::npos ? value : value.substr(0, semicolon);
  const std::size_t equals = pair.find('=');
  if (equals == std::string_view::npos || equals == 0) {
    return false;
  }
  cookie.setKey(trim_spaces(pair.substr(0, equals)));
  cookie.setValue(trim_spaces(pair.substr(equals + 1)));
  std::size_t start = semicolon == std::string_view::npos ? value.size() : semicolon + 1;
  while (start < value.size()) {
    const std::size_t end = value.find(';', start);
    const std::string attribute =
        trim_spaces(end == std::string_view::npos ? value.substr(start)
                                                  : value.substr(start, end - start));
    if (attribute == "HttpOnly") {
      cookie.setHttpOnly(true);
    } else if (attribute == "Secure") {
      cookie.setSecure(true);
    } else if (attribute.rfind("Path=", 0) == 0) {
      cookie.setPath(attribute.substr(5));
    } else if (attribute == "SameSite=Lax") {
      cookie.setSameSite(drogon::Cookie::SameSite::kLax);
    } else if (attribute == "SameSite=Strict") {
      cookie.setSameSite(drogon::Cookie::SameSite::kStrict);
    } else if (attribute == "SameSite=None") {
      cookie.setSameSite(drogon::Cookie::SameSite::kNone);
    } else if (attribute.rfind("Max-Age=", 0) == 0) {
      int max_age = 0;
      const std::string_view number = std::string_view(attribute).substr(8);
      const auto [ptr, error] =
          std::from_chars(number.data(), number.data() + number.size(), max_age);
      if (error == std::errc{} && ptr == number.data() + number.size()) {
        cookie.setMaxAge(max_age);
      }
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  return true;
}

void add_response_header(drogon::HttpResponse& response, const std::string& name,
                         const std::string& value) {
  if (is_safe_header_name(name) && is_safe_header_value(value) &&
      (name == "Set-Cookie" || name == "set-cookie")) {
    drogon::Cookie cookie;
    if (parse_set_cookie(value, cookie)) {
      response.addCookie(std::move(cookie));
      return;
    }
  }
  add_checked_header(response, name, value);
}

Response make_shutdown_response(const std::string& path) {
  if (path.rfind("/api/v1/", 0) == 0) {
    return detail::api_error_response(503, "unavailable", "The service is shutting down.");
  }
  return detail::error_page_response(503, "en", "Service unavailable",
                                     "The service is shutting down.");
}

std::int64_t unix_nanos(std::chrono::system_clock::time_point point) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(point.time_since_epoch()).count();
}

void record_http_observation(cms::obs::OtlpHttpExporter* exporter, std::string_view method,
                             int status, double duration_ms, std::int64_t start_ns,
                             std::int64_t end_ns, std::string_view traceparent) {
  if (exporter == nullptr) {
    return;
  }
  const std::string operation =
      "http." + std::string(method) + "." + std::to_string(status);
  const bool is_error = status >= 500;
  exporter->record_request(operation, duration_ms, is_error);
  cms::obs::SpanRecord span;
  span.name = operation;
  span.start_unix_ns = start_ns;
  span.end_unix_ns = end_ns;
  span.ok = !is_error;
  if (auto generated = cms::obs::generate_trace_context(true); generated.has_value()) {
    span.trace_id = generated->trace_id;
    span.span_id = generated->span_id;
    if (auto parent = cms::obs::parse_traceparent(traceparent); parent.has_value()) {
      span.trace_id = parent->trace_id;
      span.parent_span_id = parent->span_id;
    }
  }
  static_cast<void>(exporter->record_span(std::move(span)));
}

class DrogonSseSink : public SseSink {
 public:
  explicit DrogonSseSink(std::shared_ptr<drogon::ResponseStreamPtr> stream)
      : stream_(std::move(stream)) {}

  bool send(std::string_view frame) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || !stream_ || !(*stream_)) {
      return false;
    }
    return (*stream_)->send(std::string(frame));
  }

  void close() override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!closed_ && stream_ && (*stream_)) {
      (*stream_)->close();
    }
    closed_ = true;
  }

 private:
  std::mutex mutex_;
  std::shared_ptr<drogon::ResponseStreamPtr> stream_;
  bool closed_{false};
};

}  // namespace

DrogonGateway::DrogonGateway(GatewayRouter& router, JudgeStreamHub& hub, std::string static_root,
                             JudgeEventBridge* judge_bridge, DrogonGatewayOptions options)
    : router_(router),
      hub_(hub),
      static_root_(std::move(static_root)),
      bridge_(judge_bridge),
      trusted_proxies_(std::move(options.trusted_proxies)),
      gate_(std::make_shared<ResumeGate>()),
      read_pool_(std::make_unique<WorkerPool>(
          options.read_worker_threads > 0
              ? options.read_worker_threads
              : options.worker_threads - (options.worker_threads / 2),
          std::chrono::milliseconds(250), options.read_queue_capacity)),
      write_pool_(std::make_unique<WorkerPool>(
          options.write_worker_threads > 0 ? options.write_worker_threads
                                           : std::max<std::size_t>(1, options.worker_threads / 2),
          std::chrono::milliseconds(250), options.write_queue_capacity)),
      tick_interval_ms_(options.tick_interval_ms > 0 ? options.tick_interval_ms
                                                     : DEFAULT_TICK_INTERVAL_MS),
      exporter_(options.exporter) {}

DrogonGateway::~DrogonGateway() { shutdown(); }

void DrogonGateway::register_routes(drogon::HttpAppFramework& app) {
  app.setClientMaxBodySize(CLIENT_MAX_BODY_BYTES);
  trantor::EventLoop* loop = app.getLoop();
  if (loop != nullptr) {
    gate_->attach_loop(loop);
  }
  app.registerHandlerViaRegex(
      ".*",
      [this](drogon::HttpRequestPtr request)
          -> drogon::Task<drogon::HttpResponsePtr> { co_return co_await handle_http(request); });
  if (!tick_started_) {
    tick_started_ = true;
    tick_thread_ = std::thread([this]() { tick_loop(); });
  }
}

void DrogonGateway::shutdown() {
  if (shutting_down_.exchange(true)) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(tick_mutex_);
    tick_stop_ = true;
  }
  tick_cv_.notify_all();
  if (tick_thread_.joinable()) {
    tick_thread_.join();
  }
  read_pool_->stop();
  write_pool_->stop();
  if (gate_) {
    gate_->drain();
  }
  if (bridge_ != nullptr) {
    bridge_->stop();
  }
  hub_.shutdown();
}

void DrogonGateway::tick_loop() {
  std::unique_lock<std::mutex> lock(tick_mutex_);
  while (!tick_stop_) {
    const bool stopped = tick_cv_.wait_for(
        lock, std::chrono::milliseconds(tick_interval_ms_), [this]() { return tick_stop_; });
    if (stopped) {
      break;
    }
    lock.unlock();
    if (!shutting_down_.load()) {
      tick_once();
    }
    lock.lock();
  }
}

void DrogonGateway::tick_once() {
  if (shutting_down_.load()) {
    return;
  }
  hub_.tick(now_ms());
  if (bridge_ != nullptr) {
    bridge_->tick();
  }
  tick_count_.fetch_add(1);
}

drogon::HttpResponsePtr DrogonGateway::to_http_response(const Response& response) {
  auto http_response = drogon::HttpResponse::newHttpResponse();
  http_response->setStatusCode(static_cast<drogon::HttpStatusCode>(response.status));
  http_response->setContentTypeCode(drogon::CT_CUSTOM);
  http_response->setContentTypeString(response.content_type);
  http_response->setBody(response.body);
  for (const Header& header : response.headers) {
    if (header.name == "Content-Type") {
      continue;
    }
    add_response_header(*http_response, header.name, header.value);
  }
  return http_response;
}

std::string DrogonGateway::read_static_file(const std::string& path, std::size_t max_bytes) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return {};
  }
  std::string contents;
  char buffer[4096];
  while (input.read(buffer, static_cast<std::streamsize>(sizeof(buffer))) || input.gcount() > 0) {
    const auto count = input.gcount();
    if (count <= 0) {
      break;
    }
    if (contents.size() + static_cast<std::size_t>(count) > max_bytes) {
      return {};
    }
    contents.append(buffer, static_cast<std::size_t>(count));
  }
  return contents;
}

drogon::HttpResponsePtr DrogonGateway::handle_static(
    const drogon::HttpRequestPtr& request) const {
  constexpr std::string_view STATIC_PREFIX = "/static/";
  constexpr std::string_view FONTS_PREFIX = "/fonts/";
  const std::string& path = request->path();
  if (request->method() != drogon::Get) {
    Response refused = detail::error_page_response(405, "en", "Method not allowed",
                                                   "Static assets are read-only.");
    append_response_header(refused, "Allow", "GET");
    return to_http_response(refused);
  }
  std::string relative;
  if (path.rfind(STATIC_PREFIX, 0) == 0) {
    relative = path.substr(STATIC_PREFIX.size());
  } else if (path.rfind(FONTS_PREFIX, 0) == 0) {
    relative = "fonts/" + path.substr(FONTS_PREFIX.size());
  } else {
    return to_http_response(detail::error_page_response(404, "en", "Not found", "No such asset."));
  }
  const std::string content_type = content_type_for(relative);
  if (!is_safe_static_path(relative) || content_type.empty()) {
    return to_http_response(detail::error_page_response(404, "en", "Not found", "No such asset."));
  }
  const std::string full_path = static_root_ + "/" + relative;
  std::error_code error;
  if (!std::filesystem::is_regular_file(full_path, error)) {
    return to_http_response(detail::error_page_response(404, "en", "Not found", "No such asset."));
  }
  const std::string contents = read_static_file(full_path, MAX_STATIC_BYTES);
  if (contents.empty()) {
    return to_http_response(detail::error_page_response(404, "en", "Not found", "No such asset."));
  }
  auto response = drogon::HttpResponse::newHttpResponse();
  response->setStatusCode(drogon::k200OK);
  response->setContentTypeCode(drogon::CT_CUSTOM);
  response->setContentTypeString(content_type);
  response->setBody(contents);
  for (const Header& header : static_security_headers()) {
    add_checked_header(*response, header.name, header.value);
  }
  return response;
}

drogon::HttpResponsePtr DrogonGateway::stream_response(const Response& response,
                                                       std::uint64_t reservation_id) {
  std::string initial_frame;
  if (!response.sse_snapshot.empty()) {
    initial_frame = encode_sse(SseEvent{"snapshot", response.sse_snapshot,
                                        response.sse_snapshot_id, 0});
  }
  auto http_response = drogon::HttpResponse::newAsyncStreamResponse(
      [this, response, reservation_id,
       initial_frame = std::move(initial_frame)](drogon::ResponseStreamPtr stream) {
        auto shared_stream = std::make_shared<drogon::ResponseStreamPtr>(std::move(stream));
        auto sink = std::make_shared<DrogonSseSink>(shared_stream);
        if (shutting_down_.load()) {
          hub_.release(reservation_id);
          sink->close();
          return;
        }
        if (!sink->send(": stream-open\n\n")) {
          hub_.release(reservation_id);
          sink->close();
          return;
        }
        auto attached = hub_.attach(reservation_id, sink, now_ms(), initial_frame);
        if (!attached.has_value()) {
          hub_.release(reservation_id);
          const SseEvent rejected{"error",
                                  api::error_json("conflict", "stream capacity reached"), ""};
          static_cast<void>(sink->send(encode_sse(rejected)));
          sink->close();
          return;
        }
      },
      true);
  http_response->setStatusCode(static_cast<drogon::HttpStatusCode>(response.status));
  http_response->setContentTypeCode(drogon::CT_CUSTOM);
  http_response->setContentTypeString(response.content_type);
  for (const Header& header : response.headers) {
    if (header.name == "Content-Type") {
      continue;
    }
    add_response_header(*http_response, header.name, header.value);
  }
  return http_response;
}

drogon::Task<drogon::HttpResponsePtr> DrogonGateway::handle_http(
    const drogon::HttpRequestPtr& request) {
  const auto wall_start = std::chrono::system_clock::now();
  const auto steady_start = std::chrono::steady_clock::now();
  const std::string method =
      request != nullptr ? request->methodString() : std::string("GET");
  const std::string traceparent =
      request != nullptr ? std::string(request->getHeader("traceparent")) : std::string();
  auto finish = [&](int status) {
    const int64_t end_ns = unix_nanos(std::chrono::system_clock::now());
    const double duration_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                  steady_start)
            .count();
    record_http_observation(exporter_, method, status, duration_ms, unix_nanos(wall_start),
                            end_ns, traceparent);
  };
  try {
    auto response = co_await dispatch_http(request);
    const int status = response != nullptr ? static_cast<int>(response->getStatusCode()) : 500;
    finish(status);
    co_return response;
  } catch (...) {
    finish(500);
    throw;
  }
}

drogon::Task<drogon::HttpResponsePtr> DrogonGateway::dispatch_http(
    const drogon::HttpRequestPtr& request) {
  const std::string path = request->path();
  try {
    if (shutting_down_.load()) {
      co_return to_http_response(make_shutdown_response(path));
    }
    if (path.rfind("/static/", 0) == 0 || path.rfind("/fonts/", 0) == 0) {
      co_return handle_static(request);
    }
    Request neutral;
    neutral.method = request->methodString();
    neutral.path = path;
    neutral.query_string = request->query();
    for (const auto& [name, value] : request->headers()) {
      neutral.headers.push_back(Header{name, value});
    }
    std::string cookie_header;
    for (const auto& [name, value] : request->cookies()) {
      if (!cookie_header.empty()) {
        cookie_header += "; ";
      }
      cookie_header += name;
      cookie_header.push_back('=');
      cookie_header += value;
    }
    if (!cookie_header.empty()) {
      neutral.headers.push_back(Header{"Cookie", cookie_header});
    }
    neutral.body = std::string(request->body());
    std::string peer_ip;
    try {
      peer_ip = request->peerAddr().toIp();
    } catch (...) {
      peer_ip.clear();
    }
    const std::string forwarded_for = forwarded_for_value(neutral.headers);
    neutral.client_ip = resolve_client_ip(peer_ip, forwarded_for, trusted_proxies_);
    bool is_probe = false;
    for (const Header& header : neutral.headers) {
      if (header.name.rfind("x-cms-sse-probe", 0) == 0 ||
          header.name.rfind("X-CMS-SSE-Probe", 0) == 0) {
        is_probe = header.value == "1";
      }
    }
    const Request routed = std::move(neutral);
    WorkerPool& pool = (routed.method == "GET" || routed.method == "HEAD" ||
                        routed.method == "OPTIONS")
                           ? *read_pool_
                           : *write_pool_;
    Response response = co_await OffloadedCall<Response>(
        pool, gate_, [this, routed]() { return router_.handle(routed); });
    if (shutting_down_.load()) {
      co_return to_http_response(make_shutdown_response(path));
    }
    if (response.is_sse) {
      if (is_probe) {
        auto allowed = hub_.check_subscription(response.sse_session, response.sse_topic, now_ms());
        if (!allowed.has_value()) {
          const int status = allowed.error().code == ErrorCode::unavailable ? 503
                             : allowed.error().code == ErrorCode::permission_denied ? 403
                                                                                   : 429;
          Response refused;
          if (path.rfind("/api/v1/", 0) == 0) {
            refused = detail::api_error_response(status, detail::code_for(allowed.error().code),
                                                 detail::public_error_message(allowed.error()));
          } else {
            refused = detail::error_page_response(
                status, "en", status == 429 ? "Too many live streams" : "Live stream refused",
                detail::public_error_message(allowed.error()));
          }
          co_return to_http_response(refused);
        }
        Response probe_ok;
        probe_ok.status = 204;
        probe_ok.content_type = "text/plain; charset=utf-8";
        probe_ok.headers = static_security_headers();
        co_return to_http_response(probe_ok);
      }
      auto reservation = hub_.reserve(response.sse_session, response.sse_topic, now_ms(),
                                      response.sse_after_seq);
      if (!reservation.has_value()) {
        const int status = reservation.error().code == ErrorCode::unavailable ? 503
                           : reservation.error().code == ErrorCode::permission_denied ? 403
                                                                                     : 429;
        Response refused;
        if (path.rfind("/api/v1/", 0) == 0) {
          refused = detail::api_error_response(status, detail::code_for(reservation.error().code),
                                               detail::public_error_message(reservation.error()));
        } else {
          refused = detail::error_page_response(
              status, "en", status == 429 ? "Too many live streams" : "Live stream refused",
              detail::public_error_message(reservation.error()));
        }
        co_return to_http_response(refused);
      }
      if (bridge_ != nullptr && response.sse_actor.has_value()) {
        bridge_->watch(response.sse_topic, response.sse_submission_id, *response.sse_actor,
                       response.sse_after_seq);
      }
      co_return stream_response(response, *reservation);
    }
    co_return to_http_response(response);
  } catch (const GatewaySaturatedError&) {
    Response busy = path.rfind("/api/v1/", 0) == 0
                        ? detail::api_error_response(503, "unavailable",
                                                     "The service is busy; retry shortly.")
                        : detail::error_page_response(503, "en", "Service busy",
                                                      "The service is busy; retry shortly.");
    append_response_header(busy, "Retry-After", "1");
    co_return to_http_response(busy);
  } catch (const std::exception&) {
    if (shutting_down_.load()) {
      co_return to_http_response(make_shutdown_response(path));
    }
    co_return to_http_response(detail::error_page_response(
        500, "en", "Request failed", "The request could not be completed."));
  } catch (...) {
    if (shutting_down_.load()) {
      co_return to_http_response(make_shutdown_response(path));
    }
    co_return to_http_response(detail::error_page_response(
        500, "en", "Request failed", "The request could not be completed."));
  }
}

}  // namespace cms::gateway::server
