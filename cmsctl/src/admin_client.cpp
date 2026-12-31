#include <cms/ctl/admin_client.hpp>

#include <chrono>
#include <cstdlib>
#include <optional>
#include <string>

#include <grpcpp/grpcpp.h>
#include <google/protobuf/util/json_util.h>

#include <cms/rpc/client.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/admin_uds.grpc.pb.h>

namespace cms::ctl {
namespace {

auto env_value(const cms::rpc::EnvLookup& lookup, std::string_view name)
    -> std::optional<std::string> {
  if (lookup) {
    auto value = lookup(name);
    return (value && !value->empty()) ? value : std::nullopt;
  }
  const std::string key{name};
  const char* raw = std::getenv(key.c_str());
  if (raw == nullptr || raw[0] == '\0') {
    return std::nullopt;
  }
  return std::string(raw);
}

auto required_env(const cms::rpc::EnvLookup& lookup, std::string_view name) -> Result<std::string> {
  auto value = env_value(lookup, name);
  if (!value) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, std::string(name) + " is required"));
  }
  return *value;
}

auto error_code_name(ErrorCode code) noexcept -> std::string_view {
  switch (code) {
    case ErrorCode::invalid_argument:
      return "invalid_argument";
    case ErrorCode::not_found:
      return "not_found";
    case ErrorCode::permission_denied:
      return "permission_denied";
    case ErrorCode::conflict:
      return "conflict";
    case ErrorCode::unavailable:
      return "unavailable";
    case ErrorCode::internal:
      return "internal";
  }
  return "internal";
}

auto json_escape_local(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('"');
  for (const char ch : text) {
    if (ch == '"' || ch == '\\') {
      out.push_back('\\');
      out.push_back(ch);
    } else if (ch == '\n') {
      out.append("\\n");
    } else if (ch == '\r') {
      out.append("\\r");
    } else if (ch == '\t') {
      out.append("\\t");
    } else {
      out.push_back(ch);
    }
  }
  out.push_back('"');
  return out;
}

template <class Request>
auto parse_request(std::string_view params_json, Request& request) -> Result<void> {
  if (params_json.empty()) {
    return {};
  }
  const auto status = google::protobuf::util::JsonStringToMessage(std::string{params_json},
                                                                  &request);
  if (!status.ok()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "invalid request params JSON: " + status.ToString()));
  }
  return {};
}

template <class Response>
auto response_envelope(const Response& response, bool ok, std::string_view request_id,
                       std::string_view traceparent) -> Result<UdsResponse> {
  google::protobuf::util::JsonPrintOptions options;
  options.preserve_proto_field_names = true;
  std::string body;
  if (ok) {
    const auto status = google::protobuf::util::MessageToJsonString(response, &body, options);
    if (!status.ok()) {
      return std::unexpected(Error::make(ErrorCode::internal,
                                         "failed to encode admin response: " + status.ToString()));
    }
  }
  UdsResponse out;
  out.ok = ok;
  out.request_id = std::string{request_id};
  out.traceparent = std::string{traceparent};
  if (ok) {
    out.raw_json = "{\"ok\":true,\"request_id\":" + json_escape_local(request_id) +
                   ",\"traceparent\":" + json_escape_local(traceparent) + ",\"result\":" + body +
                   "}";
  } else {
    const auto mapped = cms::rpc::from_grpc_status(grpc::Status(
        grpc::StatusCode::UNKNOWN, body.empty() ? "admin RPC failed" : body));
    out.error_code = std::string{error_code_name(mapped.code)};
    out.error_message = mapped.message;
    out.raw_json = "{\"ok\":false,\"request_id\":" + json_escape_local(request_id) +
                   ",\"traceparent\":" + json_escape_local(traceparent) + ",\"error\":{\"code\":" +
                   json_escape_local(out.error_code) + ",\"message\":" +
                   json_escape_local(out.error_message) + "}}";
  }
  return out;
}

template <class Request, class Response, class Call>
auto call_admin(const AdminClientConfig& config, std::string_view params_json,
                std::string_view request_id, std::string_view traceparent, Call&& call)
    -> Result<UdsResponse> {
  auto channel = cms::rpc::make_channel(cms::rpc::ChannelConfig{
      .target = config.endpoint,
      .mtls = config.mtls,
      .expected_peer_san = config.server_san,
      .target_service = "control",
      .assertion_provider = nullptr,
      .default_call = {},
  });
  if (!channel) {
    return std::unexpected(channel.error());
  }
  auto stub = cms::v1::AdminUdsService::NewStub(*channel);
  Request request;
  if (auto parsed = parse_request(params_json, request); !parsed) {
    return std::unexpected(parsed.error());
  }
  Response response;
  grpc::ClientContext context;
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  if (!request_id.empty()) {
    context.AddMetadata("x-request-id", std::string{request_id});
  }
  if (!traceparent.empty()) {
    context.AddMetadata("traceparent", std::string{traceparent});
  }
  const auto status = call(*stub, context, request, response);
  if (!status.ok()) {
    const auto mapped = cms::rpc::from_grpc_status(status);
    UdsResponse out;
    out.ok = false;
    out.request_id = std::string{request_id};
    out.traceparent = std::string{traceparent};
    out.error_code = std::string{error_code_name(mapped.code)};
    out.error_message = mapped.message;
    out.raw_json = "{\"ok\":false,\"request_id\":" + json_escape_local(request_id) +
                   ",\"traceparent\":" + json_escape_local(traceparent) + ",\"error\":{\"code\":" +
                   json_escape_local(out.error_code) + ",\"message\":" +
                   json_escape_local(out.error_message) + "}}";
    return out;
  }
  return response_envelope(response, true, request_id, traceparent);
}

}  // namespace

auto load_admin_client_config(const cms::rpc::EnvLookup& lookup) -> Result<AdminClientConfig> {
  AdminClientConfig config;
  config.endpoint = env_value(lookup, "CMSCTL_ADMIN_ENDPOINT").value_or(
      std::string{DEFAULT_ADMIN_ENDPOINT});
  config.server_san = env_value(lookup, "CMSCTL_SERVER_SAN").value_or(
      std::string{DEFAULT_ADMIN_SERVER_SAN});
  if (!cms::rpc::service_from_peer_san(config.server_san)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMSCTL_SERVER_SAN must be cms-<service>"));
  }
  if (auto cert = required_env(lookup, "CMSCTL_MTLS_CERT_FILE"); !cert) {
    return std::unexpected(cert.error());
  } else {
    config.mtls.cert_path = *cert;
  }
  auto key = required_env(lookup, "CMSCTL_MTLS_KEY_FILE");
  if (!key) {
    return std::unexpected(key.error());
  }
  config.mtls.key_path = *key;
  auto ca = required_env(lookup, "CMSCTL_MTLS_CA_FILE");
  if (!ca) {
    return std::unexpected(ca.error());
  }
  config.mtls.ca_bundle_path = *ca;
  config.mtls.refresh_interval_seconds = 600;
  config.mtls.allowed_peer_sans = {config.server_san};
  config.mtls.identity = "cms-ops-operator";
  return config;
}

auto send_admin_request(const AdminClientConfig& config, std::string_view method,
                        std::string_view params_json, std::string_view request_id,
                        std::string_view traceparent) -> Result<UdsResponse> {
  if (method == "WhoAmI") {
    return call_admin<cms::v1::WhoAmIRequest, cms::v1::WhoAmIResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::WhoAmIRequest& req, cms::v1::WhoAmIResponse& resp) {
          return stub.WhoAmI(&ctx, req, &resp);
        });
  }
  if (method == "PlanConfig") {
    return call_admin<cms::v1::PlanConfigRequest, cms::v1::PlanConfigResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::PlanConfigRequest& req, cms::v1::PlanConfigResponse& resp) {
          return stub.PlanConfig(&ctx, req, &resp);
        });
  }
  if (method == "DiffConfig") {
    return call_admin<cms::v1::DiffConfigRequest, cms::v1::DiffConfigResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::DiffConfigRequest& req, cms::v1::DiffConfigResponse& resp) {
          return stub.DiffConfig(&ctx, req, &resp);
        });
  }
  if (method == "ApplyConfig") {
    return call_admin<cms::v1::ApplyConfigRequest, cms::v1::ApplyConfigResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::ApplyConfigRequest& req, cms::v1::ApplyConfigResponse& resp) {
          return stub.ApplyConfig(&ctx, req, &resp);
        });
  }
  if (method == "RollbackConfig") {
    return call_admin<cms::v1::RollbackConfigRequest, cms::v1::RollbackConfigResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::RollbackConfigRequest& req, cms::v1::RollbackConfigResponse& resp) {
          return stub.RollbackConfig(&ctx, req, &resp);
        });
  }
  if (method == "RotateSealKey") {
    return call_admin<cms::v1::RotateSealKeyRequest, cms::v1::RotateSealKeyResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::RotateSealKeyRequest& req, cms::v1::RotateSealKeyResponse& resp) {
          return stub.RotateSealKey(&ctx, req, &resp);
        });
  }
  if (method == "VerifyAuditChain") {
    return call_admin<cms::v1::VerifyAuditChainRequest, cms::v1::VerifyAuditChainResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::VerifyAuditChainRequest& req, cms::v1::VerifyAuditChainResponse& resp) {
          return stub.VerifyAuditChain(&ctx, req, &resp);
        });
  }
  if (method == "CreateAuditCheckpoint") {
    return call_admin<cms::v1::CreateAuditCheckpointRequest,
                      cms::v1::CreateAuditCheckpointResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::CreateAuditCheckpointRequest& req,
           cms::v1::CreateAuditCheckpointResponse& resp) {
          return stub.CreateAuditCheckpoint(&ctx, req, &resp);
        });
  }
  if (method == "GetServiceHealth") {
    return call_admin<cms::v1::GetServiceHealthRequest, cms::v1::GetServiceHealthResponse>(
        config, params_json, request_id, traceparent,
        [](cms::v1::AdminUdsService::Stub& stub, grpc::ClientContext& ctx,
           const cms::v1::GetServiceHealthRequest& req, cms::v1::GetServiceHealthResponse& resp) {
          return stub.GetServiceHealth(&ctx, req, &resp);
        });
  }
  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "unknown admin method: " + std::string{method}));
}

}  // namespace cms::ctl
