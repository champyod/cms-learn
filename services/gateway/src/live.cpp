#include <cms/gateway/live.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <unistd.h>

#include <cms/bus/nats_bus.hpp>
#include <cms/cache/l1_valkey.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/mtls.hpp>

#include "live_common.hpp"

namespace cms::gateway {
namespace {

constexpr std::int32_t MTLS_REFRESH_SECONDS = 600;
constexpr std::int64_t ASSERTION_TTL_SECONDS = 60;
constexpr std::size_t L1_CAPACITY = 1024;
constexpr std::uint32_t TASK_CACHE_TTL_SECONDS = 300;
constexpr std::string_view GATEWAY_VALKEY_PASSWORD_ENV = "CMS_GATEWAY_VALKEY_PASSWORD";

Result<std::string> parse_endpoint(std::string_view endpoint) {
  constexpr std::string_view SCHEME = "https://";
  if (endpoint.rfind(SCHEME, 0) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "live endpoint must be an https:// URL"));
  }
  std::string_view rest = endpoint.substr(SCHEME.size());
  const std::size_t slash = rest.find('/');
  const std::string_view authority = slash == std::string_view::npos ? rest : rest.substr(0, slash);
  if (slash != std::string_view::npos && rest.substr(slash) != "/") {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "live endpoint must not carry a path"));
  }
  if (authority.empty() || authority.size() > 255 ||
      authority.find('@') != std::string_view::npos ||
      authority.find('?') != std::string_view::npos ||
      authority.find('#') != std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "live endpoint host:port is malformed"));
  }
  for (const char character : authority) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7FU) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "live endpoint contains control bytes"));
    }
  }
  return std::string(authority);
}

Result<std::shared_ptr<grpc::Channel>> make_service_channel(
    std::string_view service, const std::string& target, const cms::rpc::MtlsConfig& mtls) {
  cms::rpc::ChannelConfig config;
  config.target = target;
  config.mtls = mtls;
  config.expected_peer_san = "cms-" + std::string(service);
  config.target_service = std::string(service);
  auto channel = cms::rpc::make_channel(config);
  if (!channel) {
    return std::unexpected(
        Error::make(channel.error().code,
                    "gateway channel to " + std::string(service) + " failed: " +
                        channel.error().message));
  }
  return channel;
}

struct HostPort {
  std::string host;
  std::uint16_t port{0};
  bool is_tls{true};
};

Result<HostPort> parse_host_port(std::string_view url, std::string_view tls_scheme,
                                 std::string_view plain_scheme, std::uint16_t default_port,
                                 std::string_view label) {
  const bool tls = url.rfind(std::string(tls_scheme) + "://", 0) == 0;
  const bool plain = !tls && url.rfind(std::string(plain_scheme) + "://", 0) == 0;
  if (!tls && !plain) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        std::string(label) + " must start with " + std::string(tls_scheme) + ":// or " +
            std::string(plain_scheme) + "://"));
  }
  std::string_view rest = url.substr(url.find("://") + 3);
  if (rest.empty() || rest.find_first_of("/?# \t\r\n") != std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, std::string(label) + " is malformed"));
  }
  HostPort out;
  out.is_tls = tls;
  const std::size_t colon = rest.rfind(':');
  if (colon != std::string_view::npos) {
    out.host = std::string(rest.substr(0, colon));
    const std::string_view port_text = rest.substr(colon + 1);
    unsigned int port = 0;
    const auto [ptr, error] =
        std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (error != std::errc{} || ptr != port_text.data() + port_text.size() || port == 0 ||
        port > 65535) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, std::string(label) + " port is invalid"));
    }
    out.port = static_cast<std::uint16_t>(port);
  } else {
    out.host = std::string(rest);
    out.port = default_port;
  }
  if (out.host.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, std::string(label) + " host is missing"));
  }
  return out;
}

cms::bus::NatsClientConfig nats_config(const LiveConfig& config) {
  auto parsed = parse_host_port(config.nats_url, "tls", "nats", 4222, "NATS URL");
  cms::bus::NatsClientConfig out;
  if (parsed.has_value()) {
    out.host = parsed->host;
    out.port = parsed->port;
    out.tls_enabled = parsed->is_tls;
  }
  out.require_tls = false;
  out.tls_ca_file = config.nats_ca_file;
  out.tls_cert_file = config.nats_cert_file;
  out.tls_key_file = config.nats_key_file;
  out.tls_server_name =
      config.nats_server_name.empty() ? out.host : config.nats_server_name;
  out.client_name = "cms-gateway";
  return out;
}

std::string trim_secret(std::string value) {
  while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
    value.pop_back();
  }
  return value;
}

Result<std::shared_ptr<cms::cache::L1Valkey>> make_valkey(const LiveConfig& config) {
  auto parsed = parse_host_port(config.valkey_url, "rediss", "redis", 6379, "Valkey URL");
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  std::string password_env = std::string(GATEWAY_VALKEY_PASSWORD_ENV);
  if (!config.valkey_password_file.empty()) {
    std::ifstream input(config.valkey_password_file, std::ios::binary);
    if (!input) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "Valkey password file is unreadable: " +
                                           config.valkey_password_file));
    }
    std::string password;
    std::getline(input, password);
    password = trim_secret(std::move(password));
    if (password.empty()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "Valkey password file is empty"));
    }
    if (::setenv(password_env.c_str(), password.c_str(), 1) != 0) {
      return std::unexpected(
          Error::make(ErrorCode::internal, "failed to export Valkey password"));
    }
  } else if (std::getenv("CMS_VALKEY_PASSWORD") != nullptr) {
    password_env = "CMS_VALKEY_PASSWORD";
  }
  cms::cache::ValkeyConfig cfg;
  cfg.host = parsed->host;
  cfg.port = parsed->port;
  cfg.password_env_name = password_env;
  cfg.default_ttl_seconds = TASK_CACHE_TTL_SECONDS;
  cfg.max_entries = L1_CAPACITY;
  cfg.tls_enabled = parsed->is_tls;
  cfg.tls_ca_file = config.valkey_ca_file;
  cfg.tls_cert_file = config.valkey_cert_file;
  cfg.tls_key_file = config.valkey_key_file;
  cfg.tls_server_name =
      config.valkey_server_name.empty() ? parsed->host : config.valkey_server_name;
  if (auto valid = cms::cache::validate_valkey_config(cfg); !valid) {
    return std::unexpected(
        Error::make(valid.error().code, "gateway Valkey: " + valid.error().message));
  }
  return std::make_shared<cms::cache::L1Valkey>(std::move(cfg), L1_CAPACITY);
}

std::string instance_name(const LiveConfig& config) {
  std::string raw = config.instance;
  if (raw.empty()) {
    if (const char* env = std::getenv("CMS_GATEWAY_INSTANCE"); env != nullptr) {
      raw = env;
    }
  }
  if (raw.empty()) {
    std::array<char, 128> hostname{};
    if (::gethostname(hostname.data(), hostname.size() - 1) == 0) {
      raw = hostname.data();
    }
  }
  if (raw.empty()) {
    raw = "gateway";
  }
  std::string out;
  out.reserve(raw.size());
  for (const char ch : raw) {
    const bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    out.push_back(allowed ? ch : '-');
  }
  if (out.empty()) {
    out = "gateway";
  }
  return out;
}

class LiveBackendImpl final : public LiveBackend {
 public:
  LiveBackendImpl(live_detail::SharedChannels channels, const LiveConfig& config,
                  std::shared_ptr<TaskMetadataCache> cache,
                  std::shared_ptr<JudgeEventSource> judge_source,
                  std::unique_ptr<live_detail::ControlInvalidationWatcher> control_watcher)
      : channels_(std::move(channels)),
        task_cache_(std::move(cache)),
        judge_source_(std::move(judge_source)),
        control_watcher_(std::move(control_watcher)),
        auth_(live_detail::make_live_auth_client(channels_, config.public_origin)),
        bank_(live_detail::make_live_bank_client(channels_, task_cache_.get())),
        classroom_(live_detail::make_live_classroom_client(channels_)),
        admin_(live_detail::make_live_admin_client(channels_)) {
    submission_ = live_detail::make_live_submission_client(channels_, *bank_, task_cache_.get());
  }

  GatewayServices services() override {
    return GatewayServices{auth_.get(), bank_.get(), classroom_.get(), submission_.get(),
                           admin_.get()};
  }

  std::shared_ptr<JudgeEventSource> judge_source() override { return judge_source_; }

 private:
  live_detail::SharedChannels channels_;
  std::shared_ptr<TaskMetadataCache> task_cache_;
  std::shared_ptr<JudgeEventSource> judge_source_;
  std::unique_ptr<live_detail::ControlInvalidationWatcher> control_watcher_;
  std::unique_ptr<AuthClient> auth_;
  std::unique_ptr<BankClient> bank_;
  std::unique_ptr<ClassroomClient> classroom_;
  std::unique_ptr<SubmissionClient> submission_;
  std::unique_ptr<AdminClient> admin_;
};

}  // namespace

Result<std::unique_ptr<LiveBackend>> make_live_backend(const LiveConfig& config) {
  const std::pair<const char*, const std::string*> endpoints[] = {
      {"auth", &config.auth_endpoint},
      {"bank", &config.bank_endpoint},
      {"classroom", &config.classroom_endpoint},
      {"submission", &config.submission_endpoint},
      {"control", &config.control_endpoint}};
  std::array<std::string, 5> targets;
  constexpr std::size_t ENDPOINT_COUNT = 5;
  for (std::size_t index = 0; index < ENDPOINT_COUNT; ++index) {
    auto parsed = parse_endpoint(*endpoints[index].second);
    if (!parsed) {
      return std::unexpected(Error::make(
          parsed.error().code,
          "CMS_GATEWAY_" + std::string(endpoints[index].first) + "_ENDPOINT: " +
              parsed.error().message));
    }
    targets[index] = std::move(*parsed);
  }
  cms::rpc::MtlsConfig mtls;
  mtls.cert_path = config.mtls_cert_file;
  mtls.key_path = config.mtls_key_file;
  mtls.ca_bundle_path = config.mtls_ca_file;
  mtls.refresh_interval_seconds = MTLS_REFRESH_SECONDS;
  if (auto valid = cms::rpc::validate_mtls_file_config(mtls); !valid) {
    return std::unexpected(Error::make(valid.error().code,
                                       "gateway mTLS files: " + valid.error().message));
  }
  auto auth_channel = make_service_channel("auth", targets[0], mtls);
  if (!auth_channel) {
    return std::unexpected(auth_channel.error());
  }
  live_detail::SharedChannels channels;
  channels.auth = *auth_channel;
  auto provider = std::make_shared<cms::rpc::AuthAssertionProvider>(
      cms::rpc::AuthAssertionProvider::Options{channels.auth, ASSERTION_TTL_SECONDS});
  channels.assertions = provider;
  auto bank_channel = make_service_channel("bank", targets[1], mtls);
  if (!bank_channel) {
    return std::unexpected(bank_channel.error());
  }
  auto classroom_channel = make_service_channel("classroom", targets[2], mtls);
  if (!classroom_channel) {
    return std::unexpected(classroom_channel.error());
  }
  auto submission_channel = make_service_channel("submission", targets[3], mtls);
  if (!submission_channel) {
    return std::unexpected(submission_channel.error());
  }
  auto control_channel = make_service_channel("control", targets[4], mtls);
  if (!control_channel) {
    return std::unexpected(control_channel.error());
  }
  channels.bank = *bank_channel;
  channels.classroom = *classroom_channel;
  channels.submission = *submission_channel;
  channels.control = *control_channel;
  channels.async = std::make_shared<live_detail::GrpcCompletionQueue>();

  std::shared_ptr<TaskMetadataCache> cache = config.task_cache;
  if (!cache) {
    TaskMetadataCache::Store store;
    if (!config.valkey_url.empty()) {
      auto valkey = make_valkey(config);
      if (!valkey) {
        return std::unexpected(valkey.error());
      }
      store.get = [valkey](std::string_view ns, std::string_view key) {
        return (*valkey)->get(ns, key);
      };
      store.put = [valkey](std::string_view ns, std::string_view key, std::string_view value,
                           std::chrono::seconds ttl) {
        return (*valkey)->put(ns, key, value, ttl);
      };
      store.invalidate = [valkey](std::string_view ns, std::string_view key) {
        return (*valkey)->invalidate(ns, key);
      };
      store.invalidate_namespace = [valkey](std::string_view ns) {
        return (*valkey)->invalidate_namespace(ns);
      };
    }
    cache = std::make_shared<TaskMetadataCache>(
        std::move(store), std::chrono::seconds{TASK_CACHE_TTL_SECONDS});
  }

  std::shared_ptr<cms::bus::ConsumerTransport> judge_transport = config.judge_transport;
  std::shared_ptr<cms::bus::ConsumerTransport> control_transport = config.control_transport;
  if (!judge_transport) {
    if (config.nats_url.empty()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "CMS_NATS_URL is required for the gateway consumer"));
    }
    auto parsed_nats = parse_host_port(config.nats_url, "tls", "nats", 4222, "NATS URL");
    if (!parsed_nats) {
      return std::unexpected(parsed_nats.error());
    }
    auto client = std::make_shared<cms::bus::NatsJetStreamClient>(nats_config(config));
    judge_transport = client;
    if (!control_transport) {
      control_transport = std::make_shared<cms::bus::NatsJetStreamClient>(nats_config(config));
    }
  }
  const std::string instance = instance_name(config);
  auto judge_source =
      live_detail::make_nats_judge_source(judge_transport, "judge-events-gateway-" + instance);
  std::unique_ptr<live_detail::ControlInvalidationWatcher> control_watcher;
  if (control_transport && cache) {
    control_watcher = std::make_unique<live_detail::ControlInvalidationWatcher>(
        control_transport, "service-config-watcher-gateway-" + instance, cache);
  }
  return std::make_unique<LiveBackendImpl>(std::move(channels), config, std::move(cache),
                                           std::move(judge_source), std::move(control_watcher));
}

}  // namespace cms::gateway
