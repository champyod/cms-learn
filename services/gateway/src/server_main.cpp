#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <drogon/drogon.h>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/fakes.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/gateway/sse.hpp>

#include "drogon_gateway.hpp"

namespace {

constexpr std::string_view BASE_KEYS[] = {
    "CMS_GATEWAY_LISTEN_ADDRESS",
    "CMS_GATEWAY_LISTEN_PORT",
    "CMS_GATEWAY_STATIC_ROOT",
    "CMS_GATEWAY_PUBLIC_ORIGIN",
};
constexpr std::string_view TRANSPORT_KEYS[] = {
    "CMS_GATEWAY_AUTH_ENDPOINT",      "CMS_GATEWAY_BANK_ENDPOINT",
    "CMS_GATEWAY_CLASSROOM_ENDPOINT", "CMS_GATEWAY_SUBMISSION_ENDPOINT",
    "CMS_GATEWAY_ADMIN_ENDPOINT",     "CMS_GATEWAY_NATS_URL",
};

std::optional<std::string> environment(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') {
    return std::nullopt;
  }
  return std::string(value);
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
    if (path.find('?') != std::string_view::npos ||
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

}  // namespace

int main() {
  std::vector<std::string> missing;
  std::vector<std::string> invalid;

  const auto mode_value = environment("CMS_GATEWAY_MODE");
  const std::string mode = mode_value.value_or("production");
  if (mode != "production" && mode != "development") {
    invalid.emplace_back("CMS_GATEWAY_MODE");
  }
  const auto fake_value = environment("CMS_GATEWAY_DEV_FAKE");
  const bool dev_fake = fake_value.has_value() && *fake_value == "1";
  const bool invalid_fake_value =
      fake_value.has_value() && *fake_value != "1" && *fake_value != "0";
  if (invalid_fake_value || (mode == "development" && !dev_fake)) {
    invalid.emplace_back("CMS_GATEWAY_DEV_FAKE");
  } else if (dev_fake && mode != "development") {
    invalid.emplace_back("CMS_GATEWAY_MODE");
    invalid.emplace_back("CMS_GATEWAY_DEV_FAKE");
  }
  const bool dev_mode = mode == "development" && dev_fake;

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
  if (public_origin.has_value() &&
      !validate_origin(*public_origin, dev_mode)) {
    invalid.emplace_back("CMS_GATEWAY_PUBLIC_ORIGIN");
  }
  std::error_code error;
  if (static_root.has_value() && !std::filesystem::is_directory(*static_root, error)) {
    invalid.emplace_back("CMS_GATEWAY_STATIC_ROOT");
  }

  constexpr std::string_view ENDPOINT_KEYS[] = {
      "CMS_GATEWAY_AUTH_ENDPOINT",
      "CMS_GATEWAY_BANK_ENDPOINT",
      "CMS_GATEWAY_CLASSROOM_ENDPOINT",
      "CMS_GATEWAY_SUBMISSION_ENDPOINT",
      "CMS_GATEWAY_ADMIN_ENDPOINT",
  };
  if (!dev_mode) {
    for (const std::string_view key : TRANSPORT_KEYS) {
      if (!environment(std::string(key).c_str()).has_value()) {
        missing.emplace_back(key);
      }
    }
  }
  for (const std::string_view key : ENDPOINT_KEYS) {
    if (const auto value = environment(std::string(key).c_str()); value.has_value() &&
        !validate_endpoint(*value, dev_mode)) {
      invalid.emplace_back(key);
    }
  }
  if (const auto nats = environment("CMS_GATEWAY_NATS_URL");
      nats.has_value() && !validate_nats_url(*nats)) {
    invalid.emplace_back("CMS_GATEWAY_NATS_URL");
  }

  if (!missing.empty() || !invalid.empty()) {
    return fail_configuration(missing, invalid, "missing or invalid keys");
  }
  if (!dev_mode) {
    return fail_configuration(
        {}, {},
        "live gRPC/NATS transport clients are not built in this image; production startup refused");
  }

  cms::gateway::GatewayConfig config;
  config.public_origin = *public_origin;
  config.default_locale = "en";
  config.static_root = *static_root;
  std::unique_ptr<cms::gateway::FakeBackend> fake = cms::gateway::make_fake_backend();
  cms::gateway::GatewayServices services = fake->services();
  cms::gateway::GatewayRouter router(services, config);
  cms::gateway::JudgeStreamHub hub;
  cms::gateway::server::DrogonGateway gateway(router, hub, *static_root);

  auto& app = drogon::app();
  gateway.register_routes(app);
  app.addListener(*address, port);
  app.setThreadNum(2);
  app.run();
  return 0;
}
