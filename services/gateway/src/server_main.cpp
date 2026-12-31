#include <pthread.h>
#include <signal.h>

#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <drogon/drogon.h>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/client_ip.hpp>
#include <cms/gateway/fakes.hpp>
#include <cms/gateway/judge_bridge.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/gateway/sse.hpp>
#include <cms/obs/observability.hpp>
#ifdef CMS_GATEWAY_HAS_LIVE
#include <cms/gateway/live.hpp>
#endif

#include "drogon_gateway.hpp"

namespace {

constexpr std::string_view TRANSPORT_KEYS[] = {
    "CMS_GATEWAY_AUTH_ENDPOINT",      "CMS_GATEWAY_BANK_ENDPOINT",
    "CMS_GATEWAY_CLASSROOM_ENDPOINT", "CMS_GATEWAY_SUBMISSION_ENDPOINT",
    "CMS_GATEWAY_ADMIN_ENDPOINT",
};
constexpr std::string_view FALLBACK_ENDPOINT_KEYS[] = {
    "CMS_AUTH_ENDPOINT", "CMS_BANK_ENDPOINT", "CMS_CLASSROOM_ENDPOINT",
    "CMS_SUBMISSION_ENDPOINT", "CMS_CONTROL_ENDPOINT",
};
constexpr std::string_view DEFAULT_MTLS_CERT = "/var/lib/cms-learn/tls/tls.crt";
constexpr std::string_view DEFAULT_MTLS_KEY = "/var/lib/cms-learn/tls/tls.key";
constexpr std::string_view DEFAULT_MTLS_CA = "/var/lib/cms-learn/tls/ca.crt";
constexpr std::string_view DEFAULT_IDENTITY = "cms-gateway";
constexpr std::string_view DEFAULT_ASSERTION_ISSUER = "cms-auth";
constexpr std::size_t DEFAULT_IO_THREADS = 4;
constexpr std::size_t DEFAULT_WORKERS = cms::gateway::server::DEFAULT_WORKER_THREADS;
constexpr std::size_t MAX_THREADS = 64;

std::size_t parse_thread_count(const std::string& text, bool& is_valid) {
  std::size_t value = 0;
  const auto [ptr, error] =
      std::from_chars(text.data(), text.data() + text.size(), value);
  is_valid = error == std::errc{} && ptr == text.data() + text.size() && value >= 1 &&
             value <= MAX_THREADS;
  return is_valid ? value : 0;
}

std::optional<std::string> environment(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') {
    return std::nullopt;
  }
  return std::string(value);
}

std::string environment_or(const char* name, std::string_view fallback) {
  if (auto value = environment(name); value.has_value()) {
    return *value;
  }
  return std::string(fallback);
}

bool has_control_or_space(std::string_view text) {
  for (const char character : text) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7fU) {
      return true;
    }
  }
  return false;
}

bool valid_host_port(std::string_view authority, bool allow_port) {
  if (authority.empty() || authority.find('@') != std::string_view::npos ||
      authority.find('?') != std::string_view::npos ||
      authority.find('#') != std::string_view::npos ||
      authority.find('/') != std::string_view::npos) {
    return false;
  }
  std::string_view host = authority;
  std::string_view port;
  bool has_port = false;
  if (authority.front() == '[') {
    const std::size_t close = authority.find(']');
    if (close == std::string_view::npos || close == 1) {
      return false;
    }
    host = authority.substr(1, close - 1);
    const std::string_view rest = authority.substr(close + 1);
    if (!rest.empty()) {
      if (rest.front() != ':') {
        return false;
      }
      port = rest.substr(1);
      has_port = true;
    }
    for (const char character : host) {
      const bool valid = (character >= '0' && character <= '9') ||
                         (character >= 'a' && character <= 'f') ||
                         (character >= 'A' && character <= 'F') || character == ':' ||
                         character == '.';
      if (!valid) {
        return false;
      }
    }
  } else {
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      if (authority.find(':') != colon) {
        return false;
      }
      host = authority.substr(0, colon);
      port = authority.substr(colon + 1);
      has_port = true;
    }
    if (host.empty()) {
      return false;
    }
    for (const char character : host) {
      const bool valid = (character >= 'a' && character <= 'z') ||
                         (character >= 'A' && character <= 'Z') ||
                         (character >= '0' && character <= '9') || character == '.' ||
                         character == '-';
      if (!valid) {
        return false;
      }
    }
  }
  if (!has_port) {
    return port.empty();
  }
  if (!allow_port || port.empty() || port.size() > 5) {
    return false;
  }
  for (const char character : port) {
    if (character < '0' || character > '9') {
      return false;
    }
  }
  int value = 0;
  const auto [ptr, ec] = std::from_chars(port.data(), port.data() + port.size(), value);
  return ec == std::errc{} && ptr == port.data() + port.size() && value > 0 && value <= 65535;
}

bool validate_origin(std::string_view value, bool allow_http) {
  if (value.empty() || has_control_or_space(value)) {
    return false;
  }
  std::string_view rest;
  if (value.rfind("https://", 0) == 0) {
    rest = value.substr(8);
  } else if (allow_http && value.rfind("http://", 0) == 0) {
    rest = value.substr(7);
  } else {
    return false;
  }
  return valid_host_port(rest, true) || valid_host_port(rest, false);
}

bool validate_endpoint(std::string_view value, bool allow_http) {
  if (value.empty() || has_control_or_space(value)) {
    return false;
  }
  const std::size_t scheme_end = value.find("://");
  if (scheme_end == std::string_view::npos) {
    return false;
  }
  const std::string_view scheme = value.substr(0, scheme_end);
  const bool scheme_ok = scheme == "https" || (allow_http && scheme == "http");
  if (!scheme_ok) {
    return false;
  }
  std::string_view rest = value.substr(scheme_end + 3);
  const std::size_t slash = rest.find('/');
  const std::string_view authority =
      slash == std::string_view::npos ? rest : rest.substr(0, slash);
  if (!valid_host_port(authority, true) && !valid_host_port(authority, false)) {
    return false;
  }
  if (slash != std::string_view::npos) {
    const std::string_view path = rest.substr(slash);
    if (path != "/" || path.find('?') != std::string_view::npos ||
        path.find('#') != std::string_view::npos || has_control_or_space(path)) {
      return false;
    }
  }
  return true;
}

bool validate_nats_url(std::string_view value) {
  if (value.empty() || has_control_or_space(value)) {
    return false;
  }
  std::string_view rest;
  if (value.rfind("nats://", 0) == 0) {
    rest = value.substr(7);
  } else if (value.rfind("tls://", 0) == 0) {
    rest = value.substr(6);
  } else {
    return false;
  }
  return valid_host_port(rest, true) || valid_host_port(rest, false);
}

std::uint16_t parse_port(const std::string& text, bool& is_valid) {
  int value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  is_valid = ec == std::errc{} && ptr == end && value > 0 && value <= 65535;
  return is_valid ? static_cast<std::uint16_t>(value) : 0;
}

int fail_configuration(const std::vector<std::string>& missing,
                       const std::vector<std::string>& invalid, std::string_view reason) {
  std::cerr << "gateway configuration refused (" << reason << ")";
  if (!missing.empty()) {
    std::cerr << "; missing:";
    for (const std::string& key : missing) {
      std::cerr << ' ' << key;
    }
  }
  if (!invalid.empty()) {
    std::cerr << "; invalid:";
    for (const std::string& key : invalid) {
      std::cerr << ' ' << key;
    }
  }
  std::cerr << '\n';
  return 1;
}

std::optional<std::string> endpoint_value(std::size_t index) {
  if (auto primary = environment(std::string(TRANSPORT_KEYS[index]).c_str());
      primary.has_value()) {
    return primary;
  }
  return environment(std::string(FALLBACK_ENDPOINT_KEYS[index]).c_str());
}

}  // namespace

int main() {
  sigset_t shutdown_signals;
  sigemptyset(&shutdown_signals);
  sigaddset(&shutdown_signals, SIGINT);
  sigaddset(&shutdown_signals, SIGTERM);
  if (pthread_sigmask(SIG_BLOCK, &shutdown_signals, nullptr) != 0) {
    std::cerr << "gateway configuration refused (failed to block shutdown signals)\n";
    return 1;
  }
  std::vector<std::string> missing;
  std::vector<std::string> invalid;

  const auto mode_value = environment("CMS_GATEWAY_MODE");
  const std::string mode = mode_value.value_or("production");
  if (mode != "production" && mode != "development") {
    invalid.emplace_back("CMS_GATEWAY_MODE");
  }
  const auto fake_value = environment("CMS_GATEWAY_DEV_FAKE");
  bool fake_flag = false;
  if (fake_value.has_value()) {
    if (*fake_value == "1") {
      fake_flag = true;
    } else if (*fake_value != "0") {
      invalid.emplace_back("CMS_GATEWAY_DEV_FAKE");
    }
  }
  if (fake_flag && mode != "development") {
    invalid.emplace_back("CMS_GATEWAY_MODE");
    invalid.emplace_back("CMS_GATEWAY_DEV_FAKE");
  }
  const bool dev_fake = mode == "development" && fake_flag;
  const bool allow_http = mode == "development";

  const auto address = environment("CMS_GATEWAY_LISTEN_ADDRESS");
  const auto port_text = environment("CMS_GATEWAY_LISTEN_PORT");
  const auto static_root = environment("CMS_GATEWAY_STATIC_ROOT");
  const auto public_origin = environment("CMS_GATEWAY_PUBLIC_ORIGIN");
  if (!address.has_value()) {
    missing.emplace_back("CMS_GATEWAY_LISTEN_ADDRESS");
  }
  if (!port_text.has_value()) {
    missing.emplace_back("CMS_GATEWAY_LISTEN_PORT");
  }
  if (!static_root.has_value()) {
    missing.emplace_back("CMS_GATEWAY_STATIC_ROOT");
  }
  if (!public_origin.has_value()) {
    missing.emplace_back("CMS_GATEWAY_PUBLIC_ORIGIN");
  }

  bool valid_port = false;
  std::uint16_t port = 0;
  if (port_text.has_value()) {
    port = parse_port(*port_text, valid_port);
    if (!valid_port) {
      invalid.emplace_back("CMS_GATEWAY_LISTEN_PORT");
    }
  }
  if (address.has_value()) {
    bool address_valid = !address->empty() && address->size() <= 255;
    for (const char character : *address) {
      const bool allowed = (character >= 'a' && character <= 'z') ||
                           (character >= 'A' && character <= 'Z') ||
                           (character >= '0' && character <= '9') || character == '.' ||
                           character == ':' || character == '-' || character == '_' ||
                           character == '[' || character == ']';
      if (!allowed) {
        address_valid = false;
      }
    }
    if (!address_valid) {
      invalid.emplace_back("CMS_GATEWAY_LISTEN_ADDRESS");
    }
  }
  if (public_origin.has_value() && !validate_origin(*public_origin, allow_http)) {
    invalid.emplace_back("CMS_GATEWAY_PUBLIC_ORIGIN");
  }
  std::error_code error;
  if (static_root.has_value() && !std::filesystem::is_directory(*static_root, error)) {
    invalid.emplace_back("CMS_GATEWAY_STATIC_ROOT");
  }

  std::vector<std::string> endpoints;
  endpoints.reserve(5);
  for (std::size_t index = 0; index < 5; ++index) {
    const auto value = endpoint_value(index);
    if (value.has_value()) {
      endpoints.push_back(*value);
      if (!validate_endpoint(*value, dev_fake)) {
        invalid.emplace_back(std::string(TRANSPORT_KEYS[index]));
      }
    } else {
      endpoints.emplace_back();
      if (!dev_fake) {
        missing.emplace_back(std::string(TRANSPORT_KEYS[index]));
      }
    }
  }
  std::optional<std::string> nats_url = environment("CMS_GATEWAY_NATS_URL");
  const char* nats_key = "CMS_GATEWAY_NATS_URL";
  if (!nats_url.has_value()) {
    nats_url = environment("CMS_NATS_URL");
    nats_key = "CMS_NATS_URL";
  }
  if (nats_url.has_value() && !validate_nats_url(*nats_url)) {
    invalid.emplace_back(nats_key);
  }
  std::size_t io_threads = DEFAULT_IO_THREADS;
  if (const auto value = environment("CMS_GATEWAY_IO_THREADS"); value.has_value()) {
    bool valid = false;
    io_threads = parse_thread_count(*value, valid);
    if (!valid) {
      invalid.emplace_back("CMS_GATEWAY_IO_THREADS");
      io_threads = DEFAULT_IO_THREADS;
    }
  }
  std::size_t workers = DEFAULT_WORKERS;
  if (const auto value = environment("CMS_GATEWAY_WORKERS"); value.has_value()) {
    bool valid = false;
    workers = parse_thread_count(*value, valid);
    if (!valid) {
      invalid.emplace_back("CMS_GATEWAY_WORKERS");
      workers = DEFAULT_WORKERS;
    }
  }
  cms::gateway::TrustedProxies trusted_proxies = cms::gateway::TrustedProxies::defaults();
  if (const auto value = environment("CMS_GATEWAY_TRUSTED_PROXIES"); value.has_value()) {
    auto parsed = *value == "none" || *value == "NONE"
                      ? cms::gateway::TrustedProxies::parse("")
                      : cms::gateway::TrustedProxies::parse(*value);
    if (!parsed.has_value()) {
      invalid.emplace_back("CMS_GATEWAY_TRUSTED_PROXIES");
    } else {
      trusted_proxies = std::move(*parsed);
    }
  }
  if (!missing.empty() || !invalid.empty()) {
    return fail_configuration(missing, invalid, "missing or invalid keys");
  }

  std::unique_ptr<cms::obs::OtlpHttpExporter> exporter;
  auto otlp_config = cms::obs::OtlpExporterConfig::from_env("gateway");
  if (!otlp_config.has_value()) {
    std::cerr << "gateway OTLP configuration refused: " << otlp_config.error().message << '\n';
    return 1;
  }
  if (otlp_config->has_value()) {
    exporter = std::make_unique<cms::obs::OtlpHttpExporter>(**otlp_config);
  }

  cms::gateway::GatewayConfig config;
  config.public_origin = *public_origin;
  config.default_locale = "en";
  config.static_root = *static_root;

  std::unique_ptr<cms::gateway::FakeBackend> fake;
  std::unique_ptr<cms::gateway::LiveBackend> live;
  std::shared_ptr<cms::gateway::JudgeEventSource> judge_source;
  cms::gateway::GatewayServices services;
  if (dev_fake) {
    fake = cms::gateway::make_fake_backend();
    services = fake->services();
  } else {
#ifdef CMS_GATEWAY_HAS_LIVE
    cms::gateway::LiveConfig live_config;
    live_config.auth_endpoint = endpoints[0];
    live_config.bank_endpoint = endpoints[1];
    live_config.classroom_endpoint = endpoints[2];
    live_config.submission_endpoint = endpoints[3];
    live_config.control_endpoint = endpoints[4];
    live_config.public_origin = config.public_origin;
    live_config.mtls_cert_file =
        environment_or("CMS_MTLS_CERT_FILE", DEFAULT_MTLS_CERT);
    live_config.mtls_key_file = environment_or("CMS_MTLS_KEY_FILE", DEFAULT_MTLS_KEY);
    live_config.mtls_ca_file = environment_or("CMS_MTLS_CA_FILE", DEFAULT_MTLS_CA);
    live_config.identity = environment_or("CMS_MTLS_IDENTITY", DEFAULT_IDENTITY);
    live_config.assertion_issuer =
        environment_or("CMS_ASSERTION_ISSUER", DEFAULT_ASSERTION_ISSUER);
    live_config.instance = environment_or("CMS_GATEWAY_INSTANCE", "");
    live_config.nats_url = nats_url.value_or("");
    live_config.nats_ca_file = environment_or(
        "CMS_NATS_CA_FILE", environment_or("CMS_MTLS_CA_FILE", DEFAULT_MTLS_CA));
    live_config.nats_cert_file = environment_or(
        "CMS_NATS_CERT_FILE", environment_or("CMS_MTLS_CERT_FILE", DEFAULT_MTLS_CERT));
    live_config.nats_key_file = environment_or(
        "CMS_NATS_KEY_FILE", environment_or("CMS_MTLS_KEY_FILE", DEFAULT_MTLS_KEY));
    live_config.nats_server_name = environment_or("CMS_NATS_SERVER_NAME", "");
    live_config.valkey_url = environment_or("CMS_VALKEY_URL", "");
    live_config.valkey_password_file = environment_or("CMS_VALKEY_PASSWORD_FILE", "");
    live_config.valkey_ca_file = environment_or("CMS_VALKEY_CA_FILE", "");
    live_config.valkey_cert_file = environment_or("CMS_VALKEY_CERT_FILE", "");
    live_config.valkey_key_file = environment_or("CMS_VALKEY_KEY_FILE", "");
    live_config.valkey_server_name = environment_or("CMS_VALKEY_SERVER_NAME", "");
    auto backend = cms::gateway::make_live_backend(live_config);
    if (!backend) {
      std::cerr << "gateway live backend refused: " << backend.error().message << '\n';
      return 1;
    }
    live = std::move(*backend);
    services = live->services();
    judge_source = live->judge_source();
#else
    std::cerr << "gateway live backend refused: live gRPC transport is not built in this image\n";
    return 1;
#endif
  }

  cms::gateway::JudgeStreamHub hub;
  std::unique_ptr<cms::gateway::JudgeEventBridge> bridge;
  if (judge_source) {
    bridge = std::make_unique<cms::gateway::JudgeEventBridge>(hub, judge_source);
  }
  cms::gateway::GatewayRouter router(services, config, bridge.get());
  cms::gateway::server::DrogonGatewayOptions gateway_options;
  gateway_options.worker_threads = workers;
  gateway_options.trusted_proxies = std::move(trusted_proxies);
  gateway_options.exporter = exporter.get();
  cms::gateway::server::DrogonGateway gateway(router, hub, *static_root, bridge.get(),
                                              std::move(gateway_options));

  auto& app = drogon::app();
  gateway.register_routes(app);
  app.addListener(*address, port);
  app.setThreadNum(io_threads);
  if (exporter) {
    exporter->start();
  }
  std::thread signal_thread([&gateway, &app, &shutdown_signals]() {
    int received = 0;
    if (sigwait(&shutdown_signals, &received) != 0) {
      return;
    }
    gateway.shutdown();
    app.quit();
  });
  app.run();
  gateway.shutdown();
  if (signal_thread.joinable()) {
    signal_thread.join();
  }
  if (exporter) {
    exporter->stop();
  }
  std::_Exit(0);
}
