#include <cms/control/uds_server.hpp>

#include <poll.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/obs/observability.hpp>

#include "json_util.hpp"

namespace cms::control {
namespace {

constexpr std::size_t FRAME_HEADER_BYTES = 4;

[[nodiscard]] auto error_code_name(ErrorCode code) noexcept -> std::string_view {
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

[[nodiscard]] auto apply_socket_timeouts(int fd, std::int32_t timeout_ms) -> Result<void> {
  if (timeout_ms <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "UDS timeout_ms must be greater than 0"));
  }
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000) * 1000);
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::internal,
                    "failed to set SO_RCVTIMEO: " + std::string{std::strerror(errno)}));
  }
  if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::internal,
                    "failed to set SO_SNDTIMEO: " + std::string{std::strerror(errno)}));
  }
  return {};
}

[[nodiscard]] auto read_exact(int fd, std::uint8_t* dst, std::size_t count) -> Result<void> {
  std::size_t offset = 0;
  while (offset < count) {
    const ssize_t n = recv(fd, dst + offset, count - offset, 0);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    if (n == 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "peer closed UDS connection"));
    }
    if (errno == EINTR) {
      continue;
    }
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    "UDS read failed: " + std::string{std::strerror(errno)}));
  }
  return {};
}

[[nodiscard]] auto write_exact(int fd, const std::uint8_t* src, std::size_t count) -> Result<void> {
  std::size_t offset = 0;
  while (offset < count) {
    const ssize_t n = send(fd, src + offset, count - offset, MSG_NOSIGNAL);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    "UDS write failed: " + std::string{std::strerror(errno)}));
  }
  return {};
}

[[nodiscard]] auto lookup_username(std::uint32_t uid) -> std::string {
  std::array<char, 1024> buf{};
  passwd pw{};
  passwd* result = nullptr;
  if (getpwuid_r(static_cast<uid_t>(uid), &pw, buf.data(), buf.size(), &result) == 0 &&
      result != nullptr && result->pw_name != nullptr) {
    return std::string{result->pw_name};
  }
  return std::to_string(uid);
}

[[nodiscard]] auto default_peer_capabilities() noexcept -> cms::authz::CapabilityMask {
  cms::authz::CapabilityMask mask;
  mask.grant(cms::authz::Capability::settings_read);
  mask.grant(cms::authz::Capability::settings_write);
  mask.grant(cms::authz::Capability::settings_secret_write);
  mask.grant(cms::authz::Capability::audit_read);
  mask.grant(cms::authz::Capability::infra_read);
  return mask;
}

[[nodiscard]] auto get_string_param(const detail::JsonObject& obj, const std::string& key)
    -> std::string {
  const auto it = obj.find(key);
  if (it == obj.end() || !it->second.is_string()) {
    return "";
  }
  return it->second.as_string();
}

[[nodiscard]] auto get_int_param(const detail::JsonObject& obj, const std::string& key,
                                 std::int64_t fallback = 0) -> std::int64_t {
  const auto it = obj.find(key);
  if (it == obj.end() || !it->second.is_int()) {
    return fallback;
  }
  return it->second.as_int();
}

[[nodiscard]] auto build_ok_response(std::string_view request_id, std::string_view traceparent,
                                     const detail::JsonValue& result_obj) -> std::string {
  detail::JsonObject root;
  root.emplace("ok", detail::JsonValue{true});
  root.emplace("request_id", detail::JsonValue{std::string{request_id}});
  root.emplace("result", result_obj);
  root.emplace("traceparent", detail::JsonValue{std::string{traceparent}});
  return detail::to_canonical_json(detail::JsonValue{std::move(root)});
}

[[nodiscard]] auto build_error_response(std::string_view request_id, std::string_view traceparent,
                                        const Error& err) -> std::string {
  detail::JsonObject err_obj;
  err_obj.emplace("code", detail::JsonValue{std::string{error_code_name(err.code)}});
  err_obj.emplace("message", detail::JsonValue{err.message});
  detail::JsonObject root;
  root.emplace("error", detail::JsonValue{std::move(err_obj)});
  root.emplace("ok", detail::JsonValue{false});
  root.emplace("request_id", detail::JsonValue{std::string{request_id}});
  root.emplace("traceparent", detail::JsonValue{std::string{traceparent}});
  return detail::to_canonical_json(detail::JsonValue{std::move(root)});
}

[[nodiscard]] auto diffs_to_json(const std::vector<ConfigDiffEntry>& diffs) -> detail::JsonValue {
  detail::JsonArray arr;
  arr.reserve(diffs.size());
  for (const auto& d : diffs) {
    detail::JsonObject item;
    item.emplace("key", detail::JsonValue{d.key});
    item.emplace("kind", detail::JsonValue{d.kind});
    item.emplace("new_value_json", detail::JsonValue{d.new_value_json});
    item.emplace("old_value_json", detail::JsonValue{d.old_value_json});
    item.emplace("requires_restart", detail::JsonValue{d.requires_restart});
    arr.push_back(detail::JsonValue{std::move(item)});
  }
  return detail::JsonValue{std::move(arr)};
}

[[nodiscard]] auto record_uds_audit(AuditLedger* audit_ledger,
                                     const cms::authz::ActorContext& actor,
                                     std::string_view action, std::string_view target_kind,
                                     std::string_view target_id, std::string_view outcome,
                                     std::string_view metadata_json, std::string_view request_id)
    -> Result<void> {
  if (audit_ledger == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "audit_ledger unavailable"));
  }
  const auto appended = audit_ledger->append_entry(AppendAuditInput{
      .actor = actor,
      .verified_mtls_peer_san = "",
      .claimed_source_service = "cmsctl",
      .action = std::string{action},
      .target_kind = std::string{target_kind},
      .target_id = std::string{target_id},
      .outcome = std::string{outcome},
      .metadata_json = std::string{metadata_json},
      .request_id = std::string{request_id},
      .idempotency_key = "",
  });
  if (!appended.has_value()) {
    return std::unexpected(appended.error());
  }
  return {};
}

}  // namespace

auto validate_uds_frame_length(std::uint32_t length) -> Result<void> {
  if (length == 0 || length > MAX_UDS_FRAME_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "UDS frame length out of bounds [1, 1048576]: " + std::to_string(length)));
  }
  return {};
}

auto encode_uds_frame(std::string_view payload) -> Result<std::string> {
  if (payload.size() > MAX_UDS_FRAME_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "UDS frame payload exceeds 1 MiB limit"));
  }
  const auto length = static_cast<std::uint32_t>(payload.size());
  if (auto valid = validate_uds_frame_length(length); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  std::string framed;
  framed.reserve(FRAME_HEADER_BYTES + payload.size());
  framed.push_back(static_cast<char>((length >> 24U) & 0xFFU));
  framed.push_back(static_cast<char>((length >> 16U) & 0xFFU));
  framed.push_back(static_cast<char>((length >> 8U) & 0xFFU));
  framed.push_back(static_cast<char>(length & 0xFFU));
  framed.append(payload);
  return framed;
}

auto read_uds_frame(int fd) -> Result<std::string> {
  std::array<std::uint8_t, FRAME_HEADER_BYTES> hdr{};
  if (auto ok = read_exact(fd, hdr.data(), hdr.size()); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  const std::uint32_t length = (static_cast<std::uint32_t>(hdr[0]) << 24U) |
                               (static_cast<std::uint32_t>(hdr[1]) << 16U) |
                               (static_cast<std::uint32_t>(hdr[2]) << 8U) |
                               static_cast<std::uint32_t>(hdr[3]);
  if (auto valid = validate_uds_frame_length(length); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  std::string payload(length, '\0');
  if (auto ok = read_exact(fd, reinterpret_cast<std::uint8_t*>(payload.data()), length);
      !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  return payload;
}

auto write_uds_frame(int fd, std::string_view payload) -> Result<void> {
  auto framed = encode_uds_frame(payload);
  if (!framed.has_value()) {
    return std::unexpected(framed.error());
  }
  return write_exact(fd, reinterpret_cast<const std::uint8_t*>(framed->data()), framed->size());
}

auto is_peer_uid_gid_allowed(std::uint32_t uid, std::uint32_t gid,
                             const std::vector<std::uint32_t>& allowed_uids,
                             const std::vector<std::uint32_t>& allowed_gids) noexcept -> bool {
  if (allowed_uids.empty() && allowed_gids.empty()) {
    return false;
  }
  const bool uid_ok = std::find(allowed_uids.begin(), allowed_uids.end(), uid) != allowed_uids.end();
  const bool gid_ok = std::find(allowed_gids.begin(), allowed_gids.end(), gid) != allowed_gids.end();
  return uid_ok || gid_ok;
}

UdsServer::UdsServer(UdsServerConfig config, UdsServerHandlers handlers)
    : config_(std::move(config)), handlers_(std::move(handlers)) {
  if (config_.peer_capabilities.is_empty()) {
    config_.peer_capabilities = default_peer_capabilities();
  }
}

UdsServer::~UdsServer() { stop(); }

auto UdsServer::bind_and_listen() -> Result<void> {
  if (listen_fd_ >= 0) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "UdsServer socket is already bound"));
  }
  if (config_.timeout_ms <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "UDS timeout_ms must be greater than 0"));
  }
  if (config_.socket_path.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "socket_path must be non-empty"));
  }
  sockaddr_un addr{};
  if (config_.socket_path.size() >= sizeof(addr.sun_path)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "socket_path exceeds sun_path"));
  }

  const std::filesystem::path sock_path{config_.socket_path};
  const std::filesystem::path parent = sock_path.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    if (!std::filesystem::exists(parent, ec)) {
      std::filesystem::create_directories(parent, ec);
      if (ec) {
        return std::unexpected(
            Error::make(ErrorCode::internal,
                        "failed to create socket parent dir: " + ec.message()));
      }
    }
    if (config_.manage_parent_dir_mode && chmod(parent.c_str(), 0750) != 0) {
      return std::unexpected(
          Error::make(ErrorCode::internal,
                      "failed to chmod socket parent dir to 0750: " +
                          std::string{std::strerror(errno)}));
    }
  }

  struct stat st{};
  if (lstat(config_.socket_path.c_str(), &st) == 0) {
    if (!S_ISSOCK(st.st_mode)) {
      return std::unexpected(
          Error::make(ErrorCode::conflict,
                      "existing path is not a Unix domain socket: " + config_.socket_path));
    }
    const int probe_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe_fd >= 0) {
      sockaddr_un probe_addr{};
      probe_addr.sun_family = AF_UNIX;
      std::memcpy(probe_addr.sun_path, config_.socket_path.data(), config_.socket_path.size());
      const int probe_rc =
          connect(probe_fd, reinterpret_cast<const sockaddr*>(&probe_addr), sizeof(probe_addr));
      const int probe_err = errno;
      close(probe_fd);
      if (probe_rc == 0) {
        return std::unexpected(
            Error::make(ErrorCode::conflict,
                        "UDS socket path is already served by a live process: " +
                            config_.socket_path));
      }
      if (probe_err != ECONNREFUSED && probe_err != ENOENT) {
        return std::unexpected(
            Error::make(ErrorCode::conflict,
                        "cannot verify stale socket state: " + std::string{std::strerror(probe_err)}));
      }
    }
    if (unlink(config_.socket_path.c_str()) != 0) {
      return std::unexpected(
          Error::make(ErrorCode::internal,
                      "failed to remove stale socket: " + std::string{std::strerror(errno)}));
    }
  } else if (errno != ENOENT) {
    return std::unexpected(
        Error::make(ErrorCode::internal,
                    "failed to stat socket path: " + std::string{std::strerror(errno)}));
  }

  const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return std::unexpected(
        Error::make(ErrorCode::internal,
                    "failed to create AF_UNIX socket: " + std::string{std::strerror(errno)}));
  }

  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, config_.socket_path.data(), config_.socket_path.size());

  const mode_t prev_umask = umask(0117);
  const int bind_rc = bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
  const int bind_err = errno;
  umask(prev_umask);
  if (bind_rc != 0) {
    close(fd);
    return std::unexpected(
        Error::make(ErrorCode::internal,
                    "failed to bind UDS socket: " + std::string{std::strerror(bind_err)}));
  }

  if (chmod(config_.socket_path.c_str(), 0660) != 0) {
    close(fd);
    unlink(config_.socket_path.c_str());
    return std::unexpected(
        Error::make(ErrorCode::internal,
                    "failed to chmod UDS socket to 0660: " + std::string{std::strerror(errno)}));
  }

  if (listen(fd, 16) != 0) {
    close(fd);
    unlink(config_.socket_path.c_str());
    return std::unexpected(
        Error::make(ErrorCode::internal,
                    "failed to listen on UDS socket: " + std::string{std::strerror(errno)}));
  }

  listen_fd_ = fd;
  owns_socket_file_ = true;
  return {};
}

auto UdsServer::serve_one(std::int32_t accept_timeout_ms) -> Result<void> {
  if (listen_fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "UDS server is not bound"));
  }
  pollfd pfd{};
  pfd.fd = listen_fd_;
  pfd.events = POLLIN;
  const int ready = poll(&pfd, 1, accept_timeout_ms);
  if (ready < 0) {
    if (errno == EINTR) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "accept interrupted"));
    }
    return std::unexpected(
        Error::make(ErrorCode::internal, "poll failed: " + std::string{std::strerror(errno)}));
  }
  if (ready == 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "accept timed out"));
  }
  const int client_fd = accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
  if (client_fd < 0) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "accept4 failed: " + std::string{std::strerror(errno)}));
  }
  handle_client(client_fd);
  close(client_fd);
  return {};
}

auto UdsServer::start() -> Result<void> {
  if (listen_fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "UDS server must be bound first"));
  }
  if (accept_thread_.joinable()) {
    return std::unexpected(Error::make(ErrorCode::conflict, "UDS server is already running"));
  }
  stop_requested_.store(false);
  accept_thread_ = std::thread([this]() { run_loop(); });
  return {};
}

void UdsServer::stop() noexcept {
  stop_requested_.store(true);
  if (accept_thread_.joinable()) {
    accept_thread_.join();
  }
  if (listen_fd_ >= 0) {
    close(listen_fd_);
    listen_fd_ = -1;
  }
  if (owns_socket_file_ && !config_.socket_path.empty()) {
    unlink(config_.socket_path.c_str());
    owns_socket_file_ = false;
  }
}

auto UdsServer::socket_path() const noexcept -> std::string_view { return config_.socket_path; }

void UdsServer::run_loop() {
  while (!stop_requested_.load()) {
    const auto served = serve_one(100);
    if (!served.has_value()) {
      continue;
    }
  }
}

auto UdsServer::resolve_peer(int client_fd) const -> Result<PeerIdentity> {
  ucred cred{};
  socklen_t len = sizeof(cred);
  if (getsockopt(client_fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 || len != sizeof(cred)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied,
                    "SO_PEERCRED failed: " + std::string{std::strerror(errno)}));
  }
  const auto uid = static_cast<std::uint32_t>(cred.uid);
  const auto gid = static_cast<std::uint32_t>(cred.gid);
  const auto pid = static_cast<std::uint32_t>(cred.pid);
  return PeerIdentity{
      .uid = uid,
      .gid = gid,
      .pid = pid,
      .resolved_username = lookup_username(uid),
      .authorized = is_peer_uid_gid_allowed(uid, gid, config_.allowed_uids, config_.allowed_gids),
  };
}

auto UdsServer::build_actor(const PeerIdentity& peer) const -> cms::authz::ActorContext {
  cms::authz::ActorContext actor;
  actor.principal_id = "unix:" + std::to_string(peer.uid) + ":" + peer.resolved_username;
  actor.kind = cms::authz::ActorKind::peer_unix;
  actor.effective_caps = config_.peer_capabilities;
  actor.service_name = "cmsctl";
  return actor;
}

void UdsServer::handle_client(int client_fd) {
  if (auto timeout_ok = apply_socket_timeouts(client_fd, config_.timeout_ms);
      !timeout_ok.has_value()) {
    return;
  }
  auto peer = resolve_peer(client_fd);
  if (!peer.has_value()) {
    return;
  }
  auto raw_request = read_uds_frame(client_fd);
  if (!raw_request.has_value()) {
    const std::string err_reply =
        build_error_response(detail::generate_request_id(), "", raw_request.error());
    const auto sent_err = write_uds_frame(client_fd, err_reply);
    if (!sent_err.has_value()) {
      return;
    }
    return;
  }
  const std::string response = dispatch_request(*peer, *raw_request);
  const auto sent = write_uds_frame(client_fd, response);
  if (!sent.has_value()) {
    return;
  }
}

auto UdsServer::dispatch_request(const PeerIdentity& peer, std::string_view raw_request)
    -> std::string {
  std::string request_id = detail::generate_request_id();
  std::string traceparent;

  auto parsed = detail::parse_json_strict(raw_request);
  if (!parsed.has_value() || !parsed->is_object()) {
    return build_error_response(request_id, traceparent,
                                Error::make(ErrorCode::invalid_argument,
                                            "request must be a valid JSON object"));
  }
  const auto& root = parsed->as_object();
  const std::string caller_req_id = get_string_param(root, "request_id");
  if (!caller_req_id.empty()) {
    request_id = caller_req_id;
  }
  const std::string caller_tp = get_string_param(root, "traceparent");
  if (!caller_tp.empty()) {
    auto validated_tp = cms::obs::parse_traceparent(caller_tp);
    if (!validated_tp.has_value()) {
      return build_error_response(request_id, "", validated_tp.error());
    }
    traceparent = validated_tp->format_traceparent();
  } else {
    auto generated = cms::obs::generate_trace_context();
    if (generated.has_value()) {
      traceparent = generated->format_traceparent();
    }
  }

  const std::string method = get_string_param(root, "method");
  if (method.empty()) {
    return build_error_response(request_id, traceparent,
                                Error::make(ErrorCode::invalid_argument, "missing method field"));
  }

  detail::JsonObject params;
  if (const auto it = root.find("params"); it != root.end()) {
    if (!it->second.is_object()) {
      return build_error_response(request_id, traceparent,
                                  Error::make(ErrorCode::invalid_argument,
                                              "params must be a JSON object"));
    }
    params = it->second.as_object();
  }

  if (!peer.authorized) {
    return build_error_response(request_id, traceparent,
                                Error::make(ErrorCode::permission_denied,
                                            "SO_PEERCRED peer uid/gid is not allowlisted"));
  }

  if (method == "WhoAmI") {
    detail::JsonObject peer_obj;
    peer_obj.emplace("authorized", detail::JsonValue{peer.authorized});
    peer_obj.emplace("gid", detail::JsonValue{static_cast<std::int64_t>(peer.gid)});
    peer_obj.emplace("pid", detail::JsonValue{static_cast<std::int64_t>(peer.pid)});
    peer_obj.emplace("resolved_username", detail::JsonValue{peer.resolved_username});
    peer_obj.emplace("uid", detail::JsonValue{static_cast<std::int64_t>(peer.uid)});
    detail::JsonObject result;
    result.emplace("peer", detail::JsonValue{std::move(peer_obj)});
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  const auto actor = build_actor(peer);
  const ConfigCallContext call_ctx{
      .caller_service = "cmsctl",
      .idempotency_key = get_string_param(params, "idempotency_key"),
      .request_id = request_id,
      .traceparent = traceparent,
  };
  auto audit_failure_response = [&](const Result<void>& audited) -> std::optional<std::string> {
    if (audited.has_value()) {
      return std::nullopt;
    }
    return build_error_response(request_id, traceparent, audited.error());
  };

  if (method == "PlanConfig") {
    if (handlers_.config_store == nullptr) {
      return build_error_response(request_id, traceparent,
                                  Error::make(ErrorCode::unavailable, "config_store unavailable"));
    }
    auto plan = handlers_.config_store->plan_config(
        actor, get_string_param(params, "desired_config_json"),
        get_string_param(params, "summary"), call_ctx);
    if (!plan.has_value()) {
      if (auto failed = audit_failure_response(record_uds_audit(
              handlers_.audit_ledger, actor, "config.plan", "config_plan", "none", "failed", "{}",
              request_id));
          failed.has_value()) {
        return *failed;
      }
      return build_error_response(request_id, traceparent, plan.error());
    }
    if (auto failed = audit_failure_response(record_uds_audit(
            handlers_.audit_ledger, actor, "config.plan", "config_plan", plan->plan_id,
            "succeeded", "{}", request_id));
        failed.has_value()) {
      return *failed;
    }
    detail::JsonObject result;
    result.emplace("base_version", detail::JsonValue{plan->base_version});
    result.emplace("diffs", diffs_to_json(plan->diffs));
    result.emplace("plan_digest_sha256", detail::JsonValue{plan->plan_digest_sha256});
    result.emplace("plan_id", detail::JsonValue{plan->plan_id});
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  if (method == "DiffConfig") {
    if (handlers_.config_store == nullptr) {
      return build_error_response(request_id, traceparent,
                                  Error::make(ErrorCode::unavailable, "config_store unavailable"));
    }
    auto diffs = handlers_.config_store->diff_versions(get_int_param(params, "from_version"),
                                                       get_int_param(params, "to_version"));
    if (!diffs.has_value()) {
      return build_error_response(request_id, traceparent, diffs.error());
    }
    detail::JsonObject result;
    result.emplace("diffs", diffs_to_json(*diffs));
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  if (method == "ApplyConfig") {
    if (handlers_.config_store == nullptr) {
      return build_error_response(request_id, traceparent,
                                  Error::make(ErrorCode::unavailable, "config_store unavailable"));
    }
    const std::string plan_id = get_string_param(params, "plan_id");
    auto applied = handlers_.config_store->apply_config(
        actor, plan_id, get_string_param(params, "expected_plan_digest_sha256"), call_ctx);
    if (!applied.has_value()) {
      if (auto failed = audit_failure_response(record_uds_audit(
              handlers_.audit_ledger, actor, "config.apply", "config_plan",
              plan_id.empty() ? "none" : plan_id, "failed", "{}", request_id));
          failed.has_value()) {
        return *failed;
      }
      return build_error_response(request_id, traceparent, applied.error());
    }
    if (auto failed = audit_failure_response(record_uds_audit(
            handlers_.audit_ledger, actor, "config.apply", "config_version",
            std::to_string(applied->active_version), "succeeded", "{}", request_id));
        failed.has_value()) {
      return *failed;
    }
    detail::JsonObject result;
    result.emplace("active_version", detail::JsonValue{applied->active_version});
    result.emplace("applied_at", detail::JsonValue{applied->applied_at});
    result.emplace("replayed", detail::JsonValue{applied->replayed});
    result.emplace("snapshot_digest_sha256", detail::JsonValue{applied->snapshot_digest_sha256});
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  if (method == "RollbackConfig") {
    if (handlers_.config_store == nullptr) {
      return build_error_response(request_id, traceparent,
                                  Error::make(ErrorCode::unavailable, "config_store unavailable"));
    }
    const std::int64_t target_ver = get_int_param(params, "target_version");
    auto rolled = handlers_.config_store->rollback_config(
        actor, target_ver, get_string_param(params, "reason"), call_ctx);
    if (!rolled.has_value()) {
      if (auto failed = audit_failure_response(record_uds_audit(
              handlers_.audit_ledger, actor, "config.rollback", "config_version",
              std::to_string(target_ver), "failed", "{}", request_id));
          failed.has_value()) {
        return *failed;
      }
      return build_error_response(request_id, traceparent, rolled.error());
    }
    if (auto failed = audit_failure_response(record_uds_audit(
            handlers_.audit_ledger, actor, "config.rollback", "config_version",
            std::to_string(rolled->active_version), "succeeded", "{}", request_id));
        failed.has_value()) {
      return *failed;
    }
    detail::JsonObject result;
    result.emplace("active_version", detail::JsonValue{rolled->active_version});
    result.emplace("applied_at", detail::JsonValue{rolled->applied_at});
    result.emplace("replayed", detail::JsonValue{rolled->replayed});
    result.emplace("rolled_back_from_version", detail::JsonValue{rolled->rolled_back_from_version});
    result.emplace("snapshot_digest_sha256", detail::JsonValue{rolled->snapshot_digest_sha256});
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  if (method == "RotateSealKey") {
    if (!handlers_.rotate_seal_key) {
      return build_error_response(
          request_id, traceparent,
          Error::make(ErrorCode::unavailable, "rotate_seal_key handler unavailable"));
    }
    const std::string new_key_id = get_string_param(params, "new_master_key_id");
    auto rotated =
        handlers_.rotate_seal_key(actor, new_key_id, get_string_param(params, "reason"), call_ctx);
    if (!rotated.has_value()) {
      if (auto failed = audit_failure_response(record_uds_audit(
              handlers_.audit_ledger, actor, "secret.rotate", "master_key",
              new_key_id.empty() ? "active" : new_key_id, "failed", "{}", request_id));
          failed.has_value()) {
        return *failed;
      }
      return build_error_response(request_id, traceparent, rotated.error());
    }
    if (auto failed = audit_failure_response(record_uds_audit(
            handlers_.audit_ledger, actor, "secret.rotate", "master_key",
            rotated->active_master_key_id, "succeeded",
            "{\"rewrapped\":" + std::to_string(rotated->rewrapped_secret_count) + "}", request_id));
        failed.has_value()) {
      return *failed;
    }
    detail::JsonObject result;
    result.emplace("active_master_key_id", detail::JsonValue{rotated->active_master_key_id});
    result.emplace("rewrapped_secret_count",
                   detail::JsonValue{static_cast<std::int64_t>(rotated->rewrapped_secret_count)});
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  if (method == "VerifyAuditChain") {
    if (handlers_.audit_ledger == nullptr) {
      return build_error_response(request_id, traceparent,
                                  Error::make(ErrorCode::unavailable, "audit_ledger unavailable"));
    }
    auto verified = handlers_.audit_ledger->verify_chain(get_int_param(params, "from_seq"),
                                                         get_int_param(params, "to_seq"));
    if (!verified.has_value()) {
      return build_error_response(request_id, traceparent, verified.error());
    }
    detail::JsonObject result;
    result.emplace("broken_at_seq", detail::JsonValue{verified->broken_at_seq});
    result.emplace("checked_count", detail::JsonValue{verified->checked_count});
    result.emplace("detail", detail::JsonValue{verified->detail});
    result.emplace("valid", detail::JsonValue{verified->valid});
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  if (method == "CreateAuditCheckpoint") {
    if (!handlers_.create_checkpoint) {
      return build_error_response(
          request_id, traceparent,
          Error::make(ErrorCode::unavailable, "create_checkpoint handler unavailable"));
    }
    const std::int64_t up_to_seq = get_int_param(params, "up_to_seq");
    auto cp = handlers_.create_checkpoint(actor, up_to_seq, call_ctx);
    if (!cp.has_value()) {
      if (auto failed = audit_failure_response(record_uds_audit(
              handlers_.audit_ledger, actor, "audit.checkpoint", "audit_checkpoint",
              std::to_string(up_to_seq), "failed", "{}", request_id));
          failed.has_value()) {
        return *failed;
      }
      return build_error_response(request_id, traceparent, cp.error());
    }
    if (auto failed = audit_failure_response(record_uds_audit(
            handlers_.audit_ledger, actor, "audit.checkpoint", "audit_checkpoint",
            cp->checkpoint_id, "succeeded", "{}", request_id));
        failed.has_value()) {
      return *failed;
    }
    detail::JsonObject result;
    result.emplace("checkpoint_id", detail::JsonValue{cp->checkpoint_id});
    result.emplace("created_at", detail::JsonValue{cp->created_at});
    result.emplace("ed25519_signature_base64", detail::JsonValue{cp->ed25519_signature_base64});
    result.emplace("from_seq", detail::JsonValue{cp->from_seq});
    result.emplace("signing_key_id", detail::JsonValue{cp->signing_key_id});
    result.emplace("tip_hash_hex", detail::JsonValue{cp->tip_hash_hex});
    result.emplace("to_seq", detail::JsonValue{cp->to_seq});
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  if (method == "GetServiceHealth") {
    detail::JsonArray services;
    if (handlers_.health_provider) {
      for (const auto& entry : handlers_.health_provider()) {
        detail::JsonObject item;
        item.emplace("detail", detail::JsonValue{entry.detail});
        item.emplace("healthy", detail::JsonValue{entry.healthy});
        item.emplace("service_name", detail::JsonValue{entry.service_name});
        services.push_back(detail::JsonValue{std::move(item)});
      }
    }
    detail::JsonObject result;
    result.emplace("services", detail::JsonValue{std::move(services)});
    return build_ok_response(request_id, traceparent, detail::JsonValue{std::move(result)});
  }

  return build_error_response(request_id, traceparent,
                              Error::make(ErrorCode::not_found, "unknown admin method: " + method));
}

}  // namespace cms::control
