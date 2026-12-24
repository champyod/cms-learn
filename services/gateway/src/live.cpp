#include <cms/gateway/live.hpp>

#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/mtls.hpp>

#include "live_common.hpp"

namespace cms::gateway {
namespace {

constexpr std::int32_t MTLS_REFRESH_SECONDS = 600;
constexpr std::int64_t ASSERTION_TTL_SECONDS = 60;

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

class LiveBackendImpl final : public LiveBackend {
 public:
  LiveBackendImpl(live_detail::SharedChannels channels, const LiveConfig& config)
      : channels_(std::move(channels)),
        judge_source_(live_detail::make_live_judge_source(channels_)),
        auth_(live_detail::make_live_auth_client(channels_, config.public_origin)),
        bank_(live_detail::make_live_bank_client(channels_)),
        classroom_(live_detail::make_live_classroom_client(channels_)),
        admin_(live_detail::make_live_admin_client(channels_)) {
    submission_ = live_detail::make_live_submission_client(channels_, *bank_);
  }

  GatewayServices services() override {
    return GatewayServices{auth_.get(), bank_.get(), classroom_.get(), submission_.get(),
                           admin_.get()};
  }

  std::shared_ptr<JudgeEventSource> judge_source() override { return judge_source_; }

 private:
  live_detail::SharedChannels channels_;
  std::shared_ptr<JudgeEventSource> judge_source_;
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
  return std::make_unique<LiveBackendImpl>(std::move(channels), config);
}

}  // namespace cms::gateway
