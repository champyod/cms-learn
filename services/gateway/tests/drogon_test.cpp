#include <cms/gateway/backend.hpp>
#include <cms/gateway/fakes.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/gateway/sse.hpp>
#include <cms/obs/observability.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <drogon/drogon.h>

#include "drogon_gateway.hpp"

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

bool contains(std::string_view text, std::string_view needle) {
  return text.find(needle) != std::string_view::npos;
}

bool no_inline_style(std::string_view body) {
  std::size_t position = 0;
  while ((position = body.find('<', position)) != std::string_view::npos) {
    const std::size_t end = body.find('>', position + 1);
    if (end == std::string_view::npos) {
      return false;
    }
    const std::string_view tag = body.substr(position, end - position + 1);
    if (tag.size() > 1 && (tag[1] == '/' || tag[1] == '!' || tag[1] == '?')) {
      position = end + 1;
      continue;
    }
    std::size_t cursor = 1;
    while (cursor < tag.size() && tag[cursor] != ' ' && tag[cursor] != '>' &&
           tag[cursor] != '/') {
      ++cursor;
    }
    bool bad = false;
    while (cursor < tag.size()) {
      while (cursor < tag.size() &&
             (tag[cursor] == ' ' || tag[cursor] == '\t' || tag[cursor] == '\r' ||
              tag[cursor] == '\n' || tag[cursor] == '/')) {
        ++cursor;
      }
      if (cursor >= tag.size() || tag[cursor] == '>') {
        break;
      }
      const std::size_t name_start = cursor;
      while (cursor < tag.size() && tag[cursor] != ' ' && tag[cursor] != '\t' &&
             tag[cursor] != '\r' && tag[cursor] != '\n' && tag[cursor] != '=' &&
             tag[cursor] != '>' && tag[cursor] != '/') {
        ++cursor;
      }
      std::string name(tag.substr(name_start, cursor - name_start));
      for (char& character : name) {
        if (character >= 'A' && character <= 'Z') {
          character = static_cast<char>(character - 'A' + 'a');
        }
      }
      if (name == "style" || (name.size() > 2 && name.rfind("on", 0) == 0)) {
        bad = true;
      }
      while (cursor < tag.size() &&
             (tag[cursor] == ' ' || tag[cursor] == '\t' || tag[cursor] == '\r' ||
              tag[cursor] == '\n')) {
        ++cursor;
      }
      if (cursor < tag.size() && tag[cursor] == '=') {
        ++cursor;
        while (cursor < tag.size() && (tag[cursor] == ' ' || tag[cursor] == '\t')) {
          ++cursor;
        }
        if (cursor < tag.size() && (tag[cursor] == '"' || tag[cursor] == '\'')) {
          const char quote = tag[cursor++];
          while (cursor < tag.size() && tag[cursor] != quote) {
            ++cursor;
          }
        } else {
          while (cursor < tag.size() && tag[cursor] != ' ' && tag[cursor] != '\t' &&
                 tag[cursor] != '>' && tag[cursor] != '\r' && tag[cursor] != '\n') {
            ++cursor;
          }
        }
      }
    }
    if (bad) {
      return false;
    }
    position = end + 1;
  }
  return true;
}

int free_port() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return 0;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  int port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
    socklen_t length = sizeof(address);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) == 0) {
      port = static_cast<int>(ntohs(address.sin_port));
    }
  }
  ::close(fd);
  return port;
}

struct HttpResult {
  int status{0};
  std::string headers;
  std::string body;
};

HttpResult send_raw(int port, const std::string& request, bool read_until_marker = false,
                    std::string_view marker = {}, int timeout_seconds = 3) {
  HttpResult result;
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return result;
  }
  timeval timeout{};
  timeout.tv_sec = timeout_seconds;
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<std::uint16_t>(port));
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    ::close(fd);
    return result;
  }
  std::size_t sent = 0;
  while (sent < request.size()) {
    const ssize_t wrote = ::send(fd, request.data() + sent, request.size() - sent, 0);
    if (wrote <= 0) {
      break;
    }
    sent += static_cast<std::size_t>(wrote);
  }
  std::string raw;
  char buffer[4096];
  while (true) {
    const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
    if (received <= 0) {
      break;
    }
    raw.append(buffer, static_cast<std::size_t>(received));
    if (read_until_marker && !marker.empty() && contains(raw, marker)) {
      break;
    }
    if (raw.size() > 2 * 1024 * 1024) {
      break;
    }
  }
  ::close(fd);
  const std::size_t header_end = raw.find("\r\n\r\n");
  if (header_end == std::string::npos) {
    return result;
  }
  result.headers = raw.substr(0, header_end);
  result.body = raw.substr(header_end + 4);
  const std::size_t first_space = result.headers.find(' ');
  if (first_space != std::string::npos) {
    result.status = std::atoi(result.headers.c_str() + first_space + 1);
  }
  return result;
}

std::string header_of(const HttpResult& result, std::string_view name) {
  std::string lowered;
  lowered.reserve(result.headers.size());
  for (const char character : result.headers) {
    lowered.push_back(character >= 'A' && character <= 'Z'
                          ? static_cast<char>(character - 'A' + 'a')
                          : character);
  }
  std::string wanted;
  wanted.reserve(name.size());
  for (const char character : name) {
    wanted.push_back(character >= 'A' && character <= 'Z'
                         ? static_cast<char>(character - 'A' + 'a')
                         : character);
  }
  const std::string needle = "\r\n" + wanted + ":";
  std::size_t position = lowered.find(needle);
  if (position == std::string::npos) {
    return {};
  }
  position += needle.size();
  const std::size_t end = lowered.find("\r\n", position);
  std::string value = result.headers.substr(position, end - position);
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
    value.erase(value.begin());
  }
  return value;
}

std::string request_text(std::string method, std::string target, std::string host,
                         const std::vector<std::pair<std::string, std::string>>& headers = {},
                         const std::string& body = {}) {
  std::string request = std::move(method) + " " + std::move(target) + " HTTP/1.1\r\nHost: " +
                        std::move(host) + "\r\nConnection: close\r\n";
  for (const auto& [name, value] : headers) {
    request += name;
    request += ": ";
    request += value;
    request += "\r\n";
  }
  if (!body.empty()) {
    request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  }
  request += "\r\n";
  request += body;
  return request;
}

int open_sse_stream(int port, const std::string& host, const std::string& target) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return -1;
  }
  timeval timeout{};
  timeout.tv_sec = 3;
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<std::uint16_t>(port));
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    ::close(fd);
    return -1;
  }
  const std::string request =
      request_text("GET", target, host, {{"Authorization", "Bearer cmsl_pat_test"}});
  std::size_t sent = 0;
  while (sent < request.size()) {
    const ssize_t wrote = ::send(fd, request.data() + sent, request.size() - sent, 0);
    if (wrote <= 0) {
      ::close(fd);
      return -1;
    }
    sent += static_cast<std::size_t>(wrote);
  }
  std::string raw;
  char buffer[4096];
  while (!contains(raw, ": stream-open")) {
    const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
    if (received <= 0) {
      ::close(fd);
      return -1;
    }
    raw.append(buffer, static_cast<std::size_t>(received));
    if (raw.size() > 65536) {
      break;
    }
  }
  if (!contains(raw, ": stream-open")) {
    ::close(fd);
    return -1;
  }
  return fd;
}

std::string json_string_field(std::string_view body, std::string_view key) {
  const std::string pattern = "\"" + std::string(key) + "\":\"";
  const std::size_t start = body.find(pattern);
  if (start == std::string_view::npos) {
    return {};
  }
  const std::size_t value_start = start + pattern.size();
  const std::size_t end = body.find('"', value_start);
  if (end == std::string_view::npos) {
    return {};
  }
  return std::string(body.substr(value_start, end - value_start));
}

class NullSink : public cms::gateway::SseSink {
 public:
  bool send(std::string_view) override { return true; }
  void close() override {}
};

struct CommandResult {
  int status{1};
  std::string output;
};

CommandResult run_server_command(const std::string& command) {
  CommandResult result;
  FILE* pipe = ::popen(command.c_str(), "r");
  if (pipe == nullptr) {
    return result;
  }
  char line[512];
  while (std::fgets(line, static_cast<int>(sizeof(line)), pipe) != nullptr) {
    result.output += line;
  }
  result.status = ::pclose(pipe);
  return result;
}

std::vector<std::string> asset_refs(std::string_view body) {
  std::vector<std::string> refs;
  for (const std::string_view attribute : {"src=\"", "href=\""}) {
    std::size_t position = 0;
    while ((position = body.find(attribute, position)) != std::string_view::npos) {
      const std::size_t start = position + attribute.size();
      const std::size_t end = body.find('"', start);
      if (end == std::string_view::npos) {
        break;
      }
      const std::string value(body.substr(start, end - start));
      const bool plain_ref = value.find('?') == std::string::npos &&
                             value.find('#') == std::string::npos &&
                             (value.rfind("/static/", 0) == 0 || value.rfind("/fonts/", 0) == 0);
      if (plain_ref) {
        refs.push_back(value);
      }
      position = end + 1;
    }
  }
  return refs;
}

void test_startup_refusal(const std::filesystem::path& server_path) {
  if (!std::filesystem::is_regular_file(server_path)) {
    expect(false, "gateway server binary exists for startup test");
    return;
  }
  const std::string binary = "\"" + server_path.string() + "\"";
  const std::string base =
      "CMS_GATEWAY_LISTEN_ADDRESS=127.0.0.1 CMS_GATEWAY_LISTEN_PORT=18200 "
      "CMS_GATEWAY_STATIC_ROOT=. "
      "CMS_GATEWAY_PUBLIC_ORIGIN=https://cms.example.org ";
  const std::string transport =
      "CMS_GATEWAY_AUTH_ENDPOINT=https://auth.example.org "
      "CMS_GATEWAY_BANK_ENDPOINT=https://bank.example.org "
      "CMS_GATEWAY_CLASSROOM_ENDPOINT=https://classroom.example.org "
      "CMS_GATEWAY_SUBMISSION_ENDPOINT=https://submission.example.org "
      "CMS_GATEWAY_ADMIN_ENDPOINT=https://admin.example.org "
      "CMS_GATEWAY_NATS_URL=nats://nats.example.org:4222 ";

  const auto missing = run_server_command("env -u CMS_GATEWAY_DEV_FAKE -u CMS_GATEWAY_MODE " +
                                           binary + " 2>&1");
  expect(missing.status != 0 && contains(missing.output, "CMS_GATEWAY_LISTEN_ADDRESS") &&
             contains(missing.output, "CMS_GATEWAY_PUBLIC_ORIGIN") &&
             contains(missing.output, "CMS_GATEWAY_AUTH_ENDPOINT"),
         "server refuses startup and names base and transport keys");

  const auto base_only = run_server_command("env -u CMS_GATEWAY_AUTH_ENDPOINT " + base + binary +
                                            " 2>&1");
  expect(base_only.status != 0 && contains(base_only.output, "missing:") &&
             contains(base_only.output, "CMS_GATEWAY_AUTH_ENDPOINT") &&
             !contains(base_only.output, "CMS_GATEWAY_LISTEN_ADDRESS"),
         "base keys supplied still require all transport keys");

  const auto bad_flag =
      run_server_command("CMS_GATEWAY_DEV_FAKE=1 " + base + binary + " 2>&1");
  expect(bad_flag.status != 0 && contains(bad_flag.output, "CMS_GATEWAY_MODE") &&
             contains(bad_flag.output, "CMS_GATEWAY_DEV_FAKE") &&
             contains(bad_flag.output, "invalid:"),
         "production refuses dev fake even with the flag");

  const auto bad_origin = run_server_command(
      base + transport +
      "CMS_GATEWAY_PUBLIC_ORIGIN=http://cms.example.org " + binary + " 2>&1");
  expect(bad_origin.status != 0 && contains(bad_origin.output, "CMS_GATEWAY_PUBLIC_ORIGIN"),
         "http origin refused without development mode");
  auto run_invalid = [&](const std::string& override, const std::string& key,
                         const std::string& label) {
    const auto result =
        run_server_command(base + transport + override + " " + binary + " 2>&1");
    expect(result.status != 0 && contains(result.output, "invalid:") &&
               contains(result.output, key),
           "startup rejects " + label);
  };
  run_invalid("CMS_GATEWAY_PUBLIC_ORIGIN='https://cms.example.org/path' ",
              "CMS_GATEWAY_PUBLIC_ORIGIN", "origin with path");
  run_invalid("CMS_GATEWAY_PUBLIC_ORIGIN='https://cms.example.org?a=1' ",
              "CMS_GATEWAY_PUBLIC_ORIGIN", "origin with query");
  run_invalid("CMS_GATEWAY_PUBLIC_ORIGIN='https://cms.example.org x' ",
              "CMS_GATEWAY_PUBLIC_ORIGIN", "origin with whitespace");
  run_invalid("CMS_GATEWAY_PUBLIC_ORIGIN=\"https://cms.example.org$(printf '\\t')x\" ",
              "CMS_GATEWAY_PUBLIC_ORIGIN", "origin with control character");
  run_invalid("CMS_GATEWAY_LISTEN_ADDRESS='bad address' ",
              "CMS_GATEWAY_LISTEN_ADDRESS", "malformed listen address");
  run_invalid("CMS_GATEWAY_LISTEN_ADDRESS='127.0.0.1/bad' ",
              "CMS_GATEWAY_LISTEN_ADDRESS", "listen address with path");
  run_invalid("CMS_GATEWAY_AUTH_ENDPOINT='https://auth.example.org/path' ",
              "CMS_GATEWAY_AUTH_ENDPOINT", "endpoint with path");
  run_invalid("CMS_GATEWAY_NATS_URL='http://nats.example.org:4222' ",
              "CMS_GATEWAY_NATS_URL", "NATS URL with unsupported scheme");
  run_invalid("CMS_GATEWAY_WORKERS='0' ", "CMS_GATEWAY_WORKERS", "zero worker threads");
  run_invalid("CMS_GATEWAY_WORKERS='many' ", "CMS_GATEWAY_WORKERS",
              "non-numeric worker threads");
  run_invalid("CMS_GATEWAY_IO_THREADS='999' ", "CMS_GATEWAY_IO_THREADS",
              "out-of-range io threads");
  run_invalid("CMS_GATEWAY_TRUSTED_PROXIES='not-an-ip' ", "CMS_GATEWAY_TRUSTED_PROXIES",
              "malformed trusted proxy entry");

  const auto invalid_and_missing = run_server_command(
      "CMS_GATEWAY_LISTEN_ADDRESS=127.0.0.1 CMS_GATEWAY_LISTEN_PORT=notaport "
      "CMS_GATEWAY_PUBLIC_ORIGIN=https://cms.example.org " + transport + binary + " 2>&1");
  expect(invalid_and_missing.status != 0 && contains(invalid_and_missing.output, "missing:") &&
             contains(invalid_and_missing.output, "CMS_GATEWAY_STATIC_ROOT") &&
             contains(invalid_and_missing.output, "invalid:") &&
             contains(invalid_and_missing.output, "CMS_GATEWAY_LISTEN_PORT"),
         "missing and invalid keys are reported together");

  const auto production =
      run_server_command("env -u CMS_GATEWAY_DEV_FAKE -u CMS_GATEWAY_MODE " + base + transport +
                         binary + " 2>&1");
  expect(production.status != 0 &&
             contains(production.output, "gateway live backend refused") &&
             contains(production.output, "mTLS") &&
             !contains(production.output, "production startup refused"),
         "production selects live backend and fails loudly on missing mTLS files");

  const auto dev_live = run_server_command(
      "CMS_GATEWAY_MODE=development CMS_GATEWAY_DEV_FAKE=0 " + base + transport + binary +
      " 2>&1");
  expect(dev_live.status != 0 && contains(dev_live.output, "gateway live backend refused") &&
             !contains(dev_live.output, "CMS_GATEWAY_DEV_FAKE") &&
             !contains(dev_live.output, "invalid:"),
         "development with CMS_GATEWAY_DEV_FAKE=0 selects live backend instead of fake");

  const auto shared_endpoints = run_server_command(
      "env -u CMS_GATEWAY_DEV_FAKE -u CMS_GATEWAY_MODE -u CMS_GATEWAY_AUTH_ENDPOINT " + base +
      "CMS_AUTH_ENDPOINT=https://auth.example.org "
      "CMS_BANK_ENDPOINT=https://bank.example.org "
      "CMS_CLASSROOM_ENDPOINT=https://classroom.example.org "
      "CMS_SUBMISSION_ENDPOINT=https://submission.example.org "
      "CMS_CONTROL_ENDPOINT=https://control.example.org " + binary + " 2>&1");
  expect(shared_endpoints.status != 0 &&
             contains(shared_endpoints.output, "gateway live backend refused"),
         "production accepts shared CMS_*_ENDPOINT names as fallback");

  const auto bad_dev_flag = run_server_command(
      "CMS_GATEWAY_MODE=development CMS_GATEWAY_DEV_FAKE=yes " + base + binary + " 2>&1");
  expect(bad_dev_flag.status != 0 && contains(bad_dev_flag.output, "CMS_GATEWAY_DEV_FAKE"),
         "invalid dev flag value refused");
}


class SlowBank final : public cms::gateway::BankClient {
 public:
  SlowBank(cms::gateway::BankClient* inner, std::atomic<int>* delay_ms,
           std::atomic<int>* active_calls)
      : inner_(inner), delay_ms_(delay_ms), active_calls_(active_calls) {}

  cms::gateway::Task<cms::Result<cms::gateway::TaskPage>> list_tasks(
      const cms::gateway::SessionActor& actor, const cms::gateway::TaskQuery& query) override {
    active_calls_->fetch_add(1);
    wait();
    auto result = co_await inner_->list_tasks(actor, query);
    active_calls_->fetch_sub(1);
    co_return result;
  }

  cms::gateway::Task<cms::Result<cms::gateway::TaskDetail>> get_task(
      const cms::gateway::SessionActor& actor, std::string_view slug,
      std::string_view locale) override {
    co_return co_await inner_->get_task(actor, slug, locale);
  }

  cms::gateway::Task<cms::Result<cms::gateway::PreviewResult>> preview_statement(
      const cms::gateway::SessionActor& actor, std::string_view markdown_source,
      std::string_view locale_tag) override {
    co_return co_await inner_->preview_statement(actor, markdown_source, locale_tag);
  }

 private:
  void wait() const {
    const int delay = delay_ms_->load();
    if (delay > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    }
  }

  cms::gateway::BankClient* inner_;
  std::atomic<int>* delay_ms_;
  std::atomic<int>* active_calls_;
};

void test_concurrency(int port, const std::string& host, std::atomic<int>& delay_ms) {
  constexpr int REQUESTS = 6;
  constexpr int DELAY_MS = 300;
  delay_ms.store(DELAY_MS);
  std::vector<HttpResult> results(static_cast<std::size_t>(REQUESTS));
  std::vector<std::thread> callers;
  const auto started = std::chrono::steady_clock::now();
  for (int index = 0; index < REQUESTS; ++index) {
    callers.emplace_back([&, index]() {
      results[static_cast<std::size_t>(index)] =
          send_raw(port, request_text("GET", "/api/v1/tasks", host,
                                      {{"Authorization", "Bearer cmsl_pat_test"}}));
    });
  }
  for (std::thread& caller : callers) {
    caller.join();
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  delay_ms.store(0);
  bool all_ok = true;
  for (const HttpResult& result : results) {
    all_ok = all_ok && result.status == 200 && contains(result.body, "\"slug\":\"two-sum\"");
  }
  std::cout << "slow concurrency: " << REQUESTS << " requests of " << DELAY_MS
            << " ms completed in " << elapsed << " ms\n";
  expect(all_ok, "concurrent slow backend requests all succeed");
  expect(elapsed >= DELAY_MS - 50 && elapsed < 800,
         "slow backend calls run on more than two concurrent workers");
}

void test_body_limit(int port, const std::string& host, const std::string& origin) {
  const std::string large_password(1200000, 'a');
  const auto login = send_raw(
      port, request_text("POST", "/auth/password", host, {{"Origin", origin}},
                         "email=learner@example.org&password=" + large_password));
  expect(login.status == 401, "request body above 1 MiB reaches the router");
}


class JudgeStubSource final : public cms::gateway::JudgeEventSource {
 public:
  std::uint64_t subscribe(const std::string& topic, const std::string& submission_id,
                          const cms::gateway::SessionActor&, std::int64_t after_event_seq,
                          Callback callback) override {
    const std::uint64_t id = next_id_.fetch_add(1);
    if (callback) {
      static constexpr std::string_view PREFIX = "cms.judge.events.submission.";
      const std::string job_id =
          topic.starts_with(PREFIX) ? topic.substr(PREFIX.size()) : std::string("run");
      cms::gateway::JudgeStreamEvent event;
      event.topic = topic;
      event.job_id = job_id;
      event.submission_id = submission_id;
      event.run_id = job_id;
      event.event_seq = after_event_seq + 1;
      event.event_kind = "test_finished";
      event.test_ordinal = 1;
      event.verdict = "ok";
      event.time_ms = 5;
      event.memory_kb = 1024;
      callback(event);
    }
    return id;
  }
  void unsubscribe(std::uint64_t) override {}

 private:
  std::atomic<std::uint64_t> next_id_{1};
};

void test_setup_frame(int port, const std::string& host) {
  const auto created = send_raw(
      port, request_text("POST", "/api/v1/submissions", host,
                         {{"Authorization", "Bearer cmsl_pat_test"}},
                         "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"int main(){}\"}"));
  const std::string submission_id = json_string_field(created.body, "submission_id");
  const std::string run_id = json_string_field(created.body, "run_id");
  expect(created.status == 201 && !submission_id.empty(), "setup frame submission created");
  if (submission_id.empty()) {
    return;
  }
  const std::string target = "/api/v1/submissions/" + submission_id + "/stream";
  const auto live = send_raw(
      port, request_text("GET", target, host, {{"Authorization", "Bearer cmsl_pat_test"}}),
      true, "event: test");
  expect(live.status == 200 && contains(header_of(live, "Content-Type"), "text/event-stream") &&
             contains(live.body, "event: test") &&
             contains(live.body, "\"verdict\":\"ok\"") &&
             (run_id.empty() || contains(live.body, "id: " + run_id + ":1")),
         "event published during stream setup is buffered and delivered after attach");
}

void test_tick_under_saturation(int port, const std::string& host, std::atomic<int>& delay_ms,
                                const cms::gateway::server::DrogonGateway& gateway) {
  constexpr int REQUESTS = 8;
  constexpr int DELAY_MS = 2500;
  delay_ms.store(DELAY_MS);
  std::vector<HttpResult> results(static_cast<std::size_t>(REQUESTS));
  std::vector<std::thread> callers;
  for (int index = 0; index < REQUESTS; ++index) {
    callers.emplace_back([&, index]() {
      results[static_cast<std::size_t>(index)] =
          send_raw(port, request_text("GET", "/api/v1/tasks", host,
                                      {{"Authorization", "Bearer cmsl_pat_test"}}));
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const std::uint64_t before = gateway.tick_count();
  std::this_thread::sleep_for(std::chrono::milliseconds(2200));
  const std::uint64_t after = gateway.tick_count();
  delay_ms.store(0);
  for (std::thread& caller : callers) {
    caller.join();
  }
  bool all_ok = true;
  for (const HttpResult& result : results) {
    all_ok = all_ok && result.status == 200;
  }
  std::cout << "tick under saturation: " << (after - before) << " ticks in 2200 ms with "
            << REQUESTS << " slow requests\n";
  expect(all_ok, "saturated slow requests still complete");
  expect(after - before >= 2,
         "maintenance ticks keep firing while all request workers are busy");
}

void test_saturation(int port, const std::string& host, std::atomic<int>& delay_ms) {
  constexpr int OCCUPIED = 4;
  constexpr int QUEUED = 8;
  constexpr int SHED = 2;
  delay_ms.store(300);
  std::vector<HttpResult> results(static_cast<std::size_t>(OCCUPIED + QUEUED + SHED));
  std::vector<std::thread> callers;
  auto launch = [&](int index) {
    callers.emplace_back([&, index]() {
      results[static_cast<std::size_t>(index)] =
          send_raw(port, request_text("GET", "/api/v1/tasks", host,
                                      {{"Authorization", "Bearer cmsl_pat_test"}}));
    });
  };
  for (int index = 0; index < OCCUPIED; ++index) {
    launch(index);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  for (int index = OCCUPIED; index < OCCUPIED + QUEUED; ++index) {
    launch(index);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  for (int index = OCCUPIED + QUEUED; index < OCCUPIED + QUEUED + SHED; ++index) {
    results[static_cast<std::size_t>(index)] =
        send_raw(port, request_text("GET", "/api/v1/tasks", host,
                                    {{"Authorization", "Bearer cmsl_pat_test"}}));
  }
  for (std::thread& caller : callers) {
    caller.join();
  }
  delay_ms.store(0);
  int ok = 0;
  int busy = 0;
  bool retry_after = true;
  for (const HttpResult& result : results) {
    if (result.status == 200) {
      ++ok;
    } else if (result.status == 503) {
      ++busy;
      retry_after = retry_after && header_of(result, "Retry-After") == "1";
    }
  }
  expect(ok == OCCUPIED + QUEUED && busy == SHED && retry_after,
         "full bounded read queue sheds work with 503 and Retry-After");
}

void test_shutdown(int port, const std::string& host, std::atomic<int>& delay_ms,
                   std::atomic<int>& active_calls,
                   cms::gateway::server::DrogonGateway& gateway) {
  const auto created = send_raw(
      port, request_text("POST", "/api/v1/submissions", host,
                         {{"Authorization", "Bearer cmsl_pat_test"}},
                         "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"int main(){}\"}"));
  const std::string submission_id = json_string_field(created.body, "submission_id");
  expect(created.status == 201 && !submission_id.empty(), "shutdown: submission created");
  const int stream_fd =
      submission_id.empty()
          ? -1
          : open_sse_stream(port, host, "/api/v1/submissions/" + submission_id + "/stream");
  expect(stream_fd >= 0, "shutdown: sse stream open before shutdown");
  delay_ms.store(1500);
  std::vector<HttpResult> results(3);
  std::vector<std::thread> callers;
  for (int index = 0; index < 3; ++index) {
    callers.emplace_back([&, index]() {
      results[static_cast<std::size_t>(index)] =
          send_raw(port,
                   request_text("GET", "/api/v1/tasks", host,
                                {{"Authorization", "Bearer cmsl_pat_test"}}),
                   false, {}, 1);
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const auto started = std::chrono::steady_clock::now();
  gateway.shutdown();
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  std::cout << "shutdown with slow in-flight calls completed in " << elapsed << " ms\n";
  expect(elapsed < 700, "gateway shutdown is bounded with slow in-flight calls");
  bool stream_closed = false;
  if (stream_fd >= 0) {
    timeval read_timeout{};
    read_timeout.tv_sec = 1;
    ::setsockopt(stream_fd, SOL_SOCKET, SO_RCVTIMEO, &read_timeout, sizeof(read_timeout));
    char buffer[1024];
    for (int attempt = 0; attempt < 20 && !stream_closed; ++attempt) {
      const ssize_t received = ::recv(stream_fd, buffer, sizeof(buffer), 0);
      if (received == 0) {
        stream_closed = true;
      } else if (received < 0) {
        break;
      }
    }
    ::close(stream_fd);
  }
  expect(stream_closed, "gateway shutdown closes open SSE streams");
  const auto after_shutdown = send_raw(
      port, request_text("GET", "/api/v1/tasks", host,
                         {{"Authorization", "Bearer cmsl_pat_test"}}),
      false, {}, 2);
  expect(after_shutdown.status == 503 && contains(after_shutdown.body, "shutting down"),
         "gateway rejects new requests with 503 once shutdown begins");
  for (std::thread& caller : callers) {
    caller.join();
  }
  delay_ms.store(0);
  bool all_shutdown = true;
  for (const HttpResult& result : results) {
    all_shutdown = all_shutdown && result.status == 503;
  }
  expect(all_shutdown, "in-flight requests resume with 503 when shutdown drains them");
  bool drained = false;
  for (int attempt = 0; attempt < 300 && !drained; ++attempt) {
    drained = active_calls.load() == 0;
    if (!drained) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  expect(drained, "detached in-flight tasks finish before test teardown");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

}  // namespace

int main(int argc, char** argv) {
  static_cast<void>(argc);
  const std::filesystem::path binary_dir =
      std::filesystem::absolute(argv[0]).parent_path();
  test_startup_refusal(binary_dir / "cms_gateway_server");

  const int port = free_port();
  if (port == 0) {
    std::cerr << "FAIL: no loopback port available\n";
    return 1;
  }
  const std::string host = "127.0.0.1:" + std::to_string(port);
  const std::string origin = "http://" + host;

  auto backend = std::make_unique<cms::gateway::FakeBackend>();
  backend->sign_in();
  backend->accept_api_token();
  std::atomic<int> slow_delay_ms{0};
  std::atomic<int> slow_active_calls{0};
  const cms::gateway::GatewayServices fake_services = backend->services();
  SlowBank slow_bank(fake_services.bank, &slow_delay_ms, &slow_active_calls);
  cms::gateway::GatewayServices services = fake_services;
  services.bank = &slow_bank;
  cms::gateway::GatewayConfig config;
  config.public_origin = origin;
  config.static_root = std::string(CMS_GATEWAY_WEB_ROOT) + "/public";
  config.default_locale = "en";
  cms::gateway::GatewayRouter router(services, config);
  cms::gateway::JudgeStreamHub hub;
  auto judge_source = std::make_shared<JudgeStubSource>();
  cms::gateway::JudgeEventBridge bridge(hub, judge_source);
  cms::obs::OtlpExporterConfig exporter_config;
  exporter_config.endpoint = "http://127.0.0.1:1";
  exporter_config.service_name = "gateway";
  cms::obs::OtlpHttpExporter exporter{exporter_config};
  cms::gateway::server::DrogonGatewayOptions options;
  options.read_queue_capacity = 8;
  options.write_queue_capacity = 8;
  options.exporter = &exporter;
  cms::gateway::server::DrogonGateway gateway(router, hub, config.static_root, &bridge, options);
  expect(gateway.worker_threads() == cms::gateway::server::DEFAULT_WORKER_THREADS &&
             gateway.read_worker_threads() == 4 && gateway.write_worker_threads() == 4,
         "gateway splits read and write worker pools beyond the io thread count");

  auto& app = drogon::app();
  app.setLogLevel(trantor::Logger::kWarn);
  gateway.register_routes(app);
  app.addListener("127.0.0.1", static_cast<std::uint16_t>(port));
  app.setThreadNum(4);
  std::thread server([&app]() { app.run(); });

  bool ready = false;
  for (int attempt = 0; attempt < 100 && !ready; ++attempt) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
      ready = true;
    }
    ::close(fd);
    if (!ready) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  expect(ready, "drogon server listens");

  if (ready) {
    const auto sign_in = send_raw(port, request_text("GET", "/auth/sign-in", host));
    expect(sign_in.status == 200, "sign-in page status 200");
    const std::string csp = header_of(sign_in, "Content-Security-Policy");
    expect(contains(csp, "script-src 'self'") && contains(csp, "style-src 'self'") &&
               !contains(csp, "unsafe-inline"),
           "sign-in CSP strict");
    expect(contains(sign_in.body, "Sign in with password") &&
               contains(sign_in.body, "href=\"/static/gateway.css\""),
           "sign-in body renders with gateway stylesheet");

    const auto tasks = send_raw(
        port, request_text("GET", "/tasks", host,
                           {{"Cookie", "__Host-cms_session=test-session"}}));
    expect(tasks.status == 200 && contains(tasks.body, "Task bank"),
           "tasks page renders");
    expect(no_inline_style(tasks.body), "tasks page has no inline style attributes");
    expect(contains(header_of(tasks, "Content-Security-Policy"), "style-src 'self'"),
           "tasks CSP strict");
    expect(header_of(tasks, "Content-Language") == "en", "tasks content language");
    bool recorded_red = false;
    for (const auto& entry : exporter.metrics().snapshot()) {
      if (entry.operation == "http.GET.200" && entry.requests > 0) {
        recorded_red = true;
      }
    }
    expect(recorded_red, "gateway records RED HTTP metric with method and status");
    expect(exporter.span_queue().size() > 0, "gateway records HTTP spans");

    const auto solver = send_raw(
        port, request_text("GET", "/tasks/two-sum", host,
                           {{"Cookie", "__Host-cms_session=test-session"}}));
    expect(solver.status == 200 && contains(solver.body, "src=\"/static/island.js\""),
           "solver loads island asset");
    expect(contains(solver.body, "<math display=\"block\">") &&
               no_inline_style(solver.body),
           "solver statement has native mathml without inline style");

    const auto island = send_raw(port, request_text("GET", "/static/island.js", host));
    expect(island.status == 200 &&
               contains(header_of(island, "Content-Type"), "text/javascript") &&
               !island.body.empty(),
           "island static asset served");
    expect(contains(header_of(island, "Strict-Transport-Security"), "max-age=") &&
               header_of(island, "X-Content-Type-Options") == "nosniff" &&
               contains(header_of(island, "Referrer-Policy"), "no-referrer"),
           "static asset security headers");
    const auto gateway_css =
        send_raw(port, request_text("GET", "/static/gateway.css", host));
    expect(gateway_css.status == 200 &&
               contains(header_of(gateway_css, "Content-Type"), "text/css") &&
               contains(gateway_css.body, ".statement"),
           "gateway.css served");
    const auto forms_js = send_raw(port, request_text("GET", "/static/forms.js", host));
    expect(forms_js.status == 200 &&
               contains(header_of(forms_js, "Content-Type"), "text/javascript"),
           "forms.js served");
    const auto auth_js = send_raw(port, request_text("GET", "/static/auth.js", host));
    expect(auth_js.status == 200 &&
               contains(header_of(auth_js, "Content-Type"), "text/javascript") &&
               contains(auth_js.body, "does not support passkeys"),
           "auth.js served");
    const auto verdict_js = send_raw(port, request_text("GET", "/static/verdict.js", host));
    expect(verdict_js.status == 200 &&
               contains(header_of(verdict_js, "Content-Type"), "text/javascript") &&
               contains(verdict_js.body, "htmx:afterSwap"),
           "verdict.js served");
    const auto htmx_js = send_raw(port, request_text("GET", "/static/htmx.min.js", host));
    expect(htmx_js.status == 200 &&
               contains(header_of(htmx_js, "Content-Type"), "text/javascript") &&
               contains(htmx_js.body, "2.0.4") &&
               contains(htmx_js.body, "htmx:afterSwap"),
           "vendored htmx 2.0.4 served");
    const auto htmx_license =
        send_raw(port, request_text("GET", "/static/htmx.LICENSE.txt", host));
    expect(htmx_license.status == 200 &&
               contains(htmx_license.body, "Zero-Clause BSD"),
           "htmx licence served");
    const auto static_post =
        send_raw(port, request_text("POST", "/static/island.js", host, {}, ""));
    expect(static_post.status == 405 && header_of(static_post, "Allow") == "GET",
           "static asset non-GET returns 405 with Allow GET");
    const auto font =
        send_raw(port, request_text("GET", "/fonts/ArundinaSansMono.ttf", host));
    expect(font.status == 200 &&
               contains(header_of(font, "Content-Type"), "font/ttf") &&
               !font.body.empty(),
           "font asset served at /fonts path");
    const auto traversal = send_raw(port, request_text("GET", "/static/../CMakeLists.txt", host));
    expect(traversal.status == 404, "static traversal refused");

    const auto api_unauth = send_raw(port, request_text("GET", "/api/v1/tasks", host));
    expect(api_unauth.status == 401 &&
               contains(header_of(api_unauth, "WWW-Authenticate"), "Bearer"),
           "api 401 carries bearer challenge");
    const auto api = send_raw(
        port, request_text("GET", "/api/v1/tasks", host,
                           {{"Authorization", "Bearer cmsl_pat_test"}}));
    expect(api.status == 200 &&
               contains(header_of(api, "Content-Type"), "application/json") &&
               contains(api.body, "\"slug\":\"two-sum\"") &&
               contains(header_of(api, "Content-Security-Policy"), "default-src 'none'"),
           "api task list response");

    const auto login = send_raw(
        port, request_text("POST", "/auth/password", host, {{"Origin", origin}},
                           "email=learner@example.org&password=learner-pass"));
    expect(login.status == 303 && header_of(login, "Location") == "/tasks" &&
               contains(login.headers, "__Host-cms_session=test-session") &&
               contains(login.headers, "__Host-cms_csrf=csrf-test-token"),
           "password login redirects with session and csrf cookies");
    test_body_limit(port, host, origin);
    test_concurrency(port, host, slow_delay_ms);

    std::vector<std::string> assets;
    auto crawl = [&](const std::string& target,
                     const std::vector<std::pair<std::string, std::string>>& headers) {
      const auto response = send_raw(port, request_text("GET", target, host, headers));
      expect(response.status == 200, "route returns 200: " + target);
      const auto refs = asset_refs(response.body);
      assets.insert(assets.end(), refs.begin(), refs.end());
    };
    const std::vector<std::pair<std::string, std::string>> session_header = {
        {"Cookie", "__Host-cms_session=test-session"}};
    for (const char* target :
         {"/auth/sign-in", "/auth/passkey", "/auth/oidc", "/auth/step-up", "/tasks",
          "/tasks/two-sum", "/classrooms", "/classrooms/class-1/stream",
          "/classrooms/class-1/assignments", "/classrooms/class-1/people",
          "/classrooms/class-1/grades", "/classrooms/class-1/similarity",
          "/submissions/sub-1"}) {
      crawl(target, session_header);
    }
    crawl("/auth/totp", {{"Cookie", "__Host-cms_totp=challenge-1"}});

    const auto submit = send_raw(
        port, request_text("POST", "/submissions", host,
                           {{"Cookie", "__Host-cms_session=test-session"},
                            {"Origin", origin},
                            {"X-CSRF-Token", "csrf-test-token"},
                            {"HX-Request", "true"}},
                           "task_slug=two-sum&language=cpp&source=int+main()%7B%7D"));
    expect(submit.status == 201 &&
               contains(submit.body, "data-stream=\"/submissions/sub-1/stream\"") &&
               contains(header_of(submit, "Content-Security-Policy"), "script-src 'self'"),
           "htmx submission returns live verdict fragment");

    std::vector<std::uint64_t> reservations;
    for (int index = 0; index < 4; ++index) {
      auto reserved = hub.reserve("api:cmsl_pat_test", "cms.judge.events.submission.run-1", 0);
      expect(reserved.has_value(), "pre-stream cap fixture reserves");
      if (reserved.has_value()) {
        reservations.push_back(*reserved);
      }
    }
    const auto capped = send_raw(
        port, request_text("GET", "/api/v1/submissions/sub-1/stream", host,
                           {{"Authorization", "Bearer cmsl_pat_test"}}));
    expect(capped.status == 429 &&
               contains(header_of(capped, "Content-Type"), "application/json"),
           "sse cap refused before streaming with 429");
    for (const std::uint64_t id : reservations) {
      hub.release(id);
    }
    const auto stream = send_raw(
        port, request_text("GET", "/api/v1/submissions/sub-1/stream", host,
                           {{"Authorization", "Bearer cmsl_pat_test"}}),
        true, ": stream-open");
    expect(stream.status == 200 &&
               contains(header_of(stream, "Content-Type"), "text/event-stream") &&
               contains(stream.body, ": stream-open"),
           "sse stream opens after capacity frees");
    const auto probe = send_raw(
        port, request_text("GET", "/api/v1/submissions/sub-1/stream", host,
                           {{"Authorization", "Bearer cmsl_pat_test"},
                            {"X-CMS-SSE-Probe", "1"}}));
    expect(probe.status == 204, "sse probe returns 204 without opening a stream");
    std::vector<std::uint64_t> probe_reservations;
    for (int index = 0; index < 4; ++index) {
      auto reserved =
          hub.reserve("api:cmsl_pat_test", "cms.judge.events.submission.run-1", 0);
      if (reserved.has_value()) {
        probe_reservations.push_back(*reserved);
      }
    }
    const auto probe_capped = send_raw(
        port, request_text("GET", "/api/v1/submissions/sub-1/stream", host,
                           {{"Authorization", "Bearer cmsl_pat_test"},
                            {"X-CMS-SSE-Probe", "1"}}));
    expect(probe_capped.status == 429,
           "sse probe reports terminal capacity status");
    for (const std::uint64_t id : probe_reservations) {
      hub.release(id);
    }

    backend->sign_in(cms::gateway::ActorKind::admin);
    const auto step_up = send_raw(
        port, request_text("POST", "/auth/step-up", host,
                           {{"Cookie", "__Host-cms_session=test-session"},
                            {"Origin", origin},
                            {"X-CSRF-Token", "csrf-test-token"}},
                           "code=123456&next=%2Fadmin"));
    expect(step_up.status == 303, "admin step-up succeeds over http");
    for (const char* target :
         {"/admin", "/admin/accounts", "/admin/settings", "/admin/audit"}) {
      crawl(target, session_header);
    }
    std::sort(assets.begin(), assets.end());
    assets.erase(std::unique(assets.begin(), assets.end()), assets.end());
    expect(!assets.empty(), "crawled pages reference assets");
    for (const std::string& asset : assets) {
      const auto response = send_raw(port, request_text("GET", asset, host));
      const std::string content_type = header_of(response, "Content-Type");
      expect(response.status == 200 && !response.body.empty() &&
                 !content_type.empty(),
             "crawled asset returns 200: " + asset);
      if (asset.ends_with(".css")) {
        expect(contains(content_type, "text/css"), "css content type: " + asset);
      } else if (asset.ends_with(".js")) {
        expect(contains(content_type, "text/javascript"), "js content type: " + asset);
      }
    }
    test_setup_frame(port, host);
    test_tick_under_saturation(port, host, slow_delay_ms, gateway);
    test_saturation(port, host, slow_delay_ms);
    test_shutdown(port, host, slow_delay_ms, slow_active_calls, gateway);
  }

  app.quit();
  if (server.joinable()) {
    server.join();
  }
  if (g_failures != 0) {
    std::cerr << g_failures << " drogon gateway assertion(s) failed\n";
    return 1;
  }
  std::cout << "drogon gateway assertions passed\n";
  return 0;
}
