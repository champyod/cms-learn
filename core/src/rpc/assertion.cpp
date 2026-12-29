#include <cms/rpc/assertion.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <grpcpp/grpcpp.h>
#include <sodium.h>

#include <cms/authz/policy.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/auth.grpc.pb.h>

namespace cms::rpc {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

auto ensure_sodium() -> bool { return sodium_init() >= 0; }

auto random_hex(std::size_t byte_count) -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  std::vector<unsigned char> bytes(byte_count, 0);
  randombytes_buf(bytes.data(), bytes.size());
  std::string out;
  out.reserve(byte_count * 2U);
  for (const unsigned char value : bytes) {
    const auto byte = static_cast<unsigned int>(value);
    out.push_back(HEX_DIGITS[(byte >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[byte & 0x0FU]);
  }
  return out;
}

auto generate_request_id() -> Result<std::string> { return random_hex(16); }

auto generate_traceparent() -> Result<std::string> {
  auto trace_id = random_hex(16);
  if (!trace_id) {
    return std::unexpected(trace_id.error());
  }
  auto span_id = random_hex(8);
  if (!span_id) {
    return std::unexpected(span_id.error());
  }
  return "00-" + *trace_id + "-" + *span_id + "-01";
}

auto b64url_decode(std::string_view encoded, std::span<std::uint8_t> out) -> Result<std::size_t> {
  if (encoded.empty() || encoded.size() > out.size() * 2U) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid base64url length"));
  }
  for (const char character : encoded) {
    const bool allowed = (character >= 'A' && character <= 'Z') ||
                         (character >= 'a' && character <= 'z') ||
                         (character >= '0' && character <= '9') || character == '-' ||
                         character == '_';
    if (!allowed) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid base64url byte"));
    }
  }
  std::size_t written = 0;
  const char* end = nullptr;
  if (sodium_base642bin(out.data(), out.size(), encoded.data(), encoded.size(), nullptr, &written,
                        &end, sodium_base64_VARIANT_URLSAFE_NO_PADDING) != 0 ||
      end != encoded.data() + encoded.size()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "base64url decoding failed"));
  }
  return written;
}

auto extract_json_string(std::string_view object, std::string_view key)
    -> std::optional<std::string> {
  std::string pattern;
  pattern.reserve(key.size() + 2U);
  pattern.push_back('"');
  pattern.append(key);
  pattern.push_back('"');
  std::size_t cursor = 0;
  while (true) {
    const auto found = object.find(pattern, cursor);
    if (found == std::string_view::npos) {
      return std::nullopt;
    }
    cursor = found + pattern.size();
    std::size_t pos = cursor;
    while (pos < object.size() && (object[pos] == ' ' || object[pos] == '\t' ||
                                   object[pos] == '\n' || object[pos] == '\r')) {
      ++pos;
    }
    if (pos >= object.size() || object[pos] != ':') {
      continue;
    }
    ++pos;
    while (pos < object.size() && (object[pos] == ' ' || object[pos] == '\t' ||
                                   object[pos] == '\n' || object[pos] == '\r')) {
      ++pos;
    }
    if (pos >= object.size() || object[pos] != '"') {
      return std::nullopt;
    }
    ++pos;
    std::string value;
    while (pos < object.size()) {
      const char character = object[pos];
      if (character == '"') {
        return value;
      }
      if (character == '\\' || static_cast<unsigned char>(character) < 0x20U) {
        return std::nullopt;
      }
      value.push_back(character);
      ++pos;
    }
    return std::nullopt;
  }
}

auto split_json_objects(std::string_view array_body) -> std::vector<std::string_view> {
  std::vector<std::string_view> objects;
  std::size_t index = 0;
  while (index < array_body.size()) {
    while (index < array_body.size() &&
           (array_body[index] == ' ' || array_body[index] == ',' || array_body[index] == '\n' ||
            array_body[index] == '\r' || array_body[index] == '\t')) {
      ++index;
    }
    if (index >= array_body.size()) {
      break;
    }
    if (array_body[index] != '{') {
      return {};
    }
    const auto start = index;
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (; index < array_body.size(); ++index) {
      const char character = array_body[index];
      if (in_string) {
        if (escaped) {
          escaped = false;
        } else if (character == '\\') {
          escaped = true;
        } else if (character == '"') {
          in_string = false;
        }
        continue;
      }
      if (character == '"') {
        in_string = true;
      } else if (character == '{') {
        ++depth;
      } else if (character == '}') {
        --depth;
        if (depth == 0) {
          objects.push_back(array_body.substr(start, index - start + 1));
          ++index;
          break;
        }
      }
    }
    if (depth != 0) {
      return {};
    }
  }
  return objects;
}

auto extract_unverified_kid(std::string_view token) -> Result<std::string> {
  if (!token.starts_with(crypto::PASETO_V4_PUBLIC_HEADER)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion token header is malformed"));
  }
  const auto rest = token.substr(crypto::PASETO_V4_PUBLIC_HEADER.size());
  const auto dot = rest.rfind('.');
  if (dot == std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion token is missing kid footer"));
  }
  const auto footer_b64 = rest.substr(dot + 1);
  std::string footer;
  footer.resize(footer_b64.size());
  auto decoded_size = b64url_decode(
      footer_b64, std::span<std::uint8_t>{reinterpret_cast<std::uint8_t*>(footer.data()),
                                          footer.size()});
  if (!decoded_size) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion footer is not base64url"));
  }
  footer.resize(*decoded_size);
  constexpr std::string_view prefix = "{\"kid\":\"";
  if (!footer.starts_with(prefix) || !footer.ends_with("\"}")) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion footer must contain only kid"));
  }
  auto kid = footer.substr(prefix.size(), footer.size() - prefix.size() - 2U);
  if (kid.empty() || kid.size() > 128) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion kid is empty or too long"));
  }
  for (const char character : kid) {
    if (character == '"' || character == '\\' || static_cast<unsigned char>(character) < 0x20U) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "assertion kid contains invalid bytes"));
    }
  }
  return std::string{kid};
}

auto metadata_value(const std::multimap<grpc::string_ref, grpc::string_ref>& metadata,
                    std::string_view key) -> Result<std::string> {
  std::optional<std::string> found;
  for (const auto& [raw_key, raw_value] : metadata) {
    const std::string_view name{raw_key.data(), raw_key.size()};
    if (name != key) {
      continue;
    }
    if (found.has_value()) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "duplicate RPC metadata " + std::string(key)));
    }
    found.emplace(raw_value.data(), raw_value.size());
  }
  return found.value_or(std::string{});
}

auto peer_san_from_auth_context(const grpc::AuthContext* auth) -> Result<std::string> {
  if (auth == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "missing mTLS auth context"));
  }
  const auto identities = auth->GetPeerIdentity();
  if (identities.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "missing mTLS peer SAN"));
  }
  if (identities.size() != 1) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "mTLS peer certificate must carry exactly one SAN"));
  }
  std::string raw{identities.front().data(), identities.front().size()};
  if (!service_from_peer_san(raw)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "mTLS peer SAN is not cms-<service>"));
  }
  return raw;
}

auto is_default_exempt(std::string_view method) noexcept -> bool {
  return method == GET_JWKS_METHOD || method == MINT_ASSERTION_METHOD ||
         method == "/grpc.health.v1.Health/Check" || method == "/grpc.health.v1.Health/Watch" ||
         method == "/grpc.reflection.v1alpha.ServerReflection/ServerReflectionInfo" ||
         method == "/grpc.reflection.v1.ServerReflection/ServerReflectionInfo";
}

auto proto_actor_kind(std::string_view kind) -> Result<cms::v1::ActorKind> {
  if (kind == "learner") {
    return cms::v1::ACTOR_KIND_LEARNER;
  }
  if (kind == "admin") {
    return cms::v1::ACTOR_KIND_ADMIN;
  }
  if (kind == "service") {
    return cms::v1::ACTOR_KIND_SERVICE;
  }
  if (kind == "peer_unix") {
    return cms::v1::ACTOR_KIND_PEER_UNIX;
  }
  if (kind == "teacher") {
    return cms::v1::ACTOR_KIND_TEACHER;
  }
  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "unsupported assertion actor_kind"));
}

auto resolve_upstream_deadline(std::chrono::milliseconds explicit_value)
    -> std::chrono::milliseconds {
  if (explicit_value.count() > 0) {
    const auto clamped = std::clamp<std::int64_t>(explicit_value.count(), 1,
                                                  MAX_UPSTREAM_RPC_DEADLINE_MS);
    return std::chrono::milliseconds{clamped};
  }
  const auto from_env = parse_upstream_rpc_deadline_ms();
  if (from_env) {
    return std::chrono::milliseconds{*from_env};
  }
  return std::chrono::milliseconds{DEFAULT_UPSTREAM_RPC_DEADLINE_MS};
}

auto proto_capability(std::string_view name) -> Result<cms::v1::Capability> {
  auto parsed = authz::parse_capability(name);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  const auto index = static_cast<std::uint8_t>(*parsed) + 1U;
  if (index > cms::v1::CAPABILITY_SIMILARITY_REVIEW) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "capability has no wire enumerator"));
  }
  return static_cast<cms::v1::Capability>(index);
}

auto cache_key_for(const OutgoingCallOptions& options) -> std::string {
  std::string key = options.target_service;
  key.push_back('\n');
  key.append(options.subject.sub);
  key.push_back('\n');
  key.append(options.subject.actor_kind);
  key.push_back('\n');
  key.append(options.subject.session_id);
  key.push_back('\n');
  key.append(options.subject.credential_id);
  key.push_back('\n');
  for (const auto& cap : options.subject.caps) {
    key.append(cap);
    key.push_back(',');
  }
  return key;
}

auto metadata_has(const std::multimap<std::string, std::string>& metadata, std::string_view key)
    -> bool {
  for (const auto& [name, value] : metadata) {
    static_cast<void>(value);
    if (name == key) {
      return true;
    }
  }
  return false;
}

struct ThreadCall {
  const VerifiedCall* call{nullptr};
};

auto thread_call() noexcept -> ThreadCall& {
  static thread_local ThreadCall slot;
  return slot;
}

class AssertionServerInterceptor final : public grpc::experimental::Interceptor {
 public:
  AssertionServerInterceptor(std::shared_ptr<CallAuthenticator> authenticator,
                             grpc::experimental::ServerRpcInfo* info)
      : authenticator_(std::move(authenticator)),
        method_(info->method() == nullptr ? std::string{} : std::string{info->method()}),
        context_(info->server_context()) {}

  void Intercept(grpc::experimental::InterceptorBatchMethods* methods) override {
    const bool finalizing = methods->QueryInterceptionHookPoint(
        grpc::experimental::InterceptionHookPoints::PRE_SEND_STATUS);
    const bool cancelling = methods->QueryInterceptionHookPoint(
        grpc::experimental::InterceptionHookPoints::PRE_SEND_CANCEL);
    if (!checked_) {
      checked_ = true;
      result_ = context_ == nullptr
                    ? Result<VerifiedCall>{std::unexpected(
                          Error::make(ErrorCode::permission_denied, "missing gRPC server context"))}
                    : authenticator_->verify(*context_, method_);
      thread_call().call = result_.has_value() ? &*result_ : nullptr;
    }
    if (!result_.has_value()) {
      thread_call().call = nullptr;
      if (finalizing) {
        methods->ModifySendStatus(
            grpc::Status(grpc::StatusCode::PERMISSION_DENIED, result_.error().message));
      }
      // Never call Proceed() on failed auth so the RPC handler cannot execute.
      if (context_ != nullptr && !cancelling) {
        context_->TryCancel();
      }
      return;
    }
    if (finalizing || cancelling) {
      thread_call().call = nullptr;
    }
    methods->Proceed();
  }

 private:
  std::shared_ptr<CallAuthenticator> authenticator_;
  std::string method_;
  grpc::ServerContextBase* context_;
  bool checked_{false};
  Result<VerifiedCall> result_{std::unexpected(
      Error::make(ErrorCode::permission_denied, "assertion verification did not run"))};
};

class AssertionClientInterceptor final : public grpc::experimental::Interceptor {
 public:
  AssertionClientInterceptor(std::shared_ptr<AssertionProvider> provider,
                             OutgoingCallOptions default_call)
      : provider_(std::move(provider)), default_call_(std::move(default_call)) {}

  void Intercept(grpc::experimental::InterceptorBatchMethods* methods) override {
    if (methods->QueryInterceptionHookPoint(
            grpc::experimental::InterceptionHookPoints::PRE_SEND_INITIAL_METADATA)) {
      auto* metadata = methods->GetSendInitialMetadata();
      if (metadata != nullptr) {
        stamp(*metadata);
      }
    }
    methods->Proceed();
  }

 private:
  void stamp(std::multimap<std::string, std::string>& metadata) {
    if (!metadata_has(metadata, METADATA_REQUEST_ID)) {
      auto generated = generate_request_id();
      if (generated) {
        metadata.emplace(std::string(METADATA_REQUEST_ID), *generated);
      }
    }
    if (!metadata_has(metadata, METADATA_TRACEPARENT)) {
      auto generated = generate_traceparent();
      if (generated) {
        metadata.emplace(std::string(METADATA_TRACEPARENT), *generated);
      }
    }
    if (metadata_has(metadata, METADATA_ASSERTION)) {
      return;
    }
    OutgoingCallOptions options = default_call_;
    if (options.request_id.empty()) {
      auto request_id = generate_request_id();
      if (request_id) {
        options.request_id = *request_id;
      }
    }
    if (options.traceparent.empty()) {
      auto traceparent = generate_traceparent();
      if (traceparent) {
        options.traceparent = *traceparent;
      }
    }
    auto assertion = [&]() -> Result<OutgoingAssertion> {
      if (!options.precomputed_assertion.empty()) {
        return OutgoingAssertion{options.precomputed_assertion, 0};
      }
      return provider_->acquire(options);
    }();
    if (assertion) {
      metadata.emplace(std::string(METADATA_ASSERTION), assertion->token);
    }
  }

  std::shared_ptr<AssertionProvider> provider_;
  OutgoingCallOptions default_call_;
};

}  // namespace

void StaticKeySource::add_key(
    std::string_view kid,
    std::span<const std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES> public_key) {
  std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES> copy{};
  std::copy(public_key.begin(), public_key.end(), copy.begin());
  std::lock_guard<std::mutex> lock(mutex_);
  keys_.insert_or_assign(std::string{kid}, copy);
}

void StaticKeySource::add_keypair(std::string_view kid, const crypto::Ed25519Keypair& keypair) {
  add_key(kid, keypair.public_key());
}

auto StaticKeySource::public_key_for(std::string_view kid)
    -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = keys_.find(std::string{kid});
  if (it == keys_.end()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "unknown assertion kid"));
  }
  return it->second;
}

auto parse_jwks_keys(std::string_view jwks_json)
    -> Result<std::map<std::string, std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>>> {
  const auto keys_marker = jwks_json.find("\"keys\"");
  if (keys_marker == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "JWKS has no keys member"));
  }
  const auto open = jwks_json.find('[', keys_marker);
  if (open == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "JWKS keys is not an array"));
  }
  std::size_t close = open + 1;
  bool in_string = false;
  bool escaped = false;
  for (; close < jwks_json.size(); ++close) {
    const char character = jwks_json[close];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (character == '\\') {
        escaped = true;
      } else if (character == '"') {
        in_string = false;
      }
      continue;
    }
    if (character == '"') {
      in_string = true;
    } else if (character == ']') {
      break;
    }
  }
  if (close >= jwks_json.size()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "JWKS keys array is unterminated"));
  }
  std::map<std::string, std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> result;
  for (const auto object : split_json_objects(jwks_json.substr(open + 1, close - open - 1))) {
    const auto kty = extract_json_string(object, "kty");
    const auto crv = extract_json_string(object, "crv");
    const auto kid = extract_json_string(object, "kid");
    const auto x = extract_json_string(object, "x");
    if (!kty || !crv || !kid || !x || *kty != "OKP" || *crv != "Ed25519" || kid->empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "JWKS key is not Ed25519"));
    }
    std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES> public_key{};
    auto decoded = b64url_decode(*x, std::span<std::uint8_t>{public_key.data(), public_key.size()});
    if (!decoded || *decoded != crypto::ED25519_PUBLIC_KEY_BYTES) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "JWKS x is not 32 bytes"));
    }
    result.insert_or_assign(*kid, public_key);
  }
  return result;
}

JwksKeySource::JwksKeySource(Options options)
    : options_(std::move(options)), deadline_(resolve_upstream_deadline(options_.rpc_deadline)) {}

auto JwksKeySource::fetch_keys(const std::shared_ptr<grpc::Channel>& channel) -> Result<KeyMap> {
  auto request_id = generate_request_id();
  auto traceparent = generate_traceparent();
  if (!request_id || !traceparent) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "failed to generate RPC metadata"));
  }
  auto stub = cms::v1::AuthService::NewStub(channel);
  grpc::ClientContext context;
  context.set_deadline(std::chrono::system_clock::now() + deadline_);
  context.AddMetadata(std::string(METADATA_REQUEST_ID), *request_id);
  context.AddMetadata(std::string(METADATA_TRACEPARENT), *traceparent);
  cms::v1::GetJwksRequest request;
  cms::v1::GetJwksResponse response;
  const auto status = stub->GetJwks(&context, request, &response);
  if (!status.ok()) {
    // Upstream diagnostics stay out of caller-visible errors.
    const auto mapped = from_grpc_status(status);
    return std::unexpected(Error::make(mapped.code, "JWKS refresh failed"));
  }
  auto parsed = parse_jwks_keys(response.jwks_json());
  if (!parsed) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "JWKS response is malformed"));
  }
  return *parsed;
}

auto JwksKeySource::public_key_for(std::string_view kid)
    -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> {
  const std::string key{kid};
  const auto wait_deadline = std::chrono::steady_clock::now() + deadline_;
  while (true) {
    bool start_refresh = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto now = std::chrono::steady_clock::now();
      const bool expired = !fetched_ || now - refreshed_at_ >= options_.cache_ttl;
      const auto it = keys_.find(key);
      if (!expired && it != keys_.end()) {
        return it->second;
      }
      if (!refreshing_) {
        const bool rate_limited =
            has_attempt_ && now - last_attempt_ < options_.min_refresh_interval;
        if (rate_limited) {
          if (expired) {
            return std::unexpected(
                Error::make(ErrorCode::unavailable, "assertion key refresh is rate limited"));
          }
          return std::unexpected(
              Error::make(ErrorCode::permission_denied, "unknown assertion kid"));
        }
        refreshing_ = true;
        has_attempt_ = true;
        last_attempt_ = now;
        start_refresh = true;
      }
    }
    if (start_refresh) {
      auto fetched = options_.auth_channel
                         ? fetch_keys(options_.auth_channel)
                         : Result<KeyMap>{std::unexpected(Error::make(
                               ErrorCode::unavailable, "JWKS key source has no auth channel"))};
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (fetched) {
          keys_ = std::move(*fetched);
          refreshed_at_ = std::chrono::steady_clock::now();
          fetched_ = true;
        }
        refreshing_ = false;
      }
      refresh_finished_.notify_all();
      if (!fetched) {
        return std::unexpected(fetched.error());
      }
      continue;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    if (!refresh_finished_.wait_until(lock, wait_deadline, [this] { return !refreshing_; })) {
      const auto now = std::chrono::steady_clock::now();
      const auto it = keys_.find(key);
      if (it != keys_.end() && fetched_ && now - refreshed_at_ < options_.cache_ttl) {
        return it->second;
      }
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "assertion key refresh timed out"));
    }
  }
}

CallAuthenticator::CallAuthenticator(std::shared_ptr<AssertionKeySource> keys,
                                     IncomingAssertionPolicy policy)
    : keys_(std::move(keys)), policy_(std::move(policy)) {}

auto is_exempt_grpc_method(std::string_view method, const IncomingAssertionPolicy& policy) -> bool {
  if (is_default_exempt(method)) {
    return true;
  }
  for (const auto& exempt : policy.extra_exempt_methods) {
    if (exempt == method) {
      return true;
    }
  }
  return false;
}

auto verify_common(const std::shared_ptr<AssertionKeySource>& keys,
                   const IncomingAssertionPolicy& policy,
                   const std::multimap<grpc::string_ref, grpc::string_ref>& metadata,
                   const grpc::AuthContext* auth_context,
                   std::string_view method,
                   std::int64_t now_epoch_seconds) -> Result<VerifiedCall> {
  if (policy.expected_audience.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "expected audience is not configured"));
  }
  auto raw_peer_san = peer_san_from_auth_context(auth_context);
  if (!raw_peer_san) {
    return std::unexpected(raw_peer_san.error());
  }
  auto caller_service = service_from_peer_san(*raw_peer_san);
  if (!caller_service) {
    return std::unexpected(caller_service.error());
  }
  VerifiedCall call;
  call.peer_san = *raw_peer_san;
  call.caller_service = *caller_service;
  auto request_id = metadata_value(metadata, METADATA_REQUEST_ID);
  if (!request_id) {
    return std::unexpected(request_id.error());
  }
  auto traceparent = metadata_value(metadata, METADATA_TRACEPARENT);
  if (!traceparent) {
    return std::unexpected(traceparent.error());
  }
  // Exempt methods skip the assertion, never the mTLS caller allowlist.
  if (!is_peer_san_allowed(call.peer_san, policy.allowed_peer_sans)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "mTLS peer SAN is not an allowed caller"));
  }
  if (is_exempt_grpc_method(method, policy)) {
    call.request_id = *request_id;
    call.traceparent = *traceparent;
    call.assertion_verified = false;
    return call;
  }
  const auto assertion = metadata_value(metadata, METADATA_ASSERTION);
  if (!assertion) {
    return std::unexpected(assertion.error());
  }
  if (assertion->empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "x-cms-assertion is missing"));
  }
  if (request_id->empty()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "x-request-id is missing"));
  }
  if (traceparent->empty()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "traceparent is missing"));
  }
  if (!keys) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "assertion key source is not configured"));
  }
  auto kid = extract_unverified_kid(*assertion);
  if (!kid) {
    return std::unexpected(kid.error());
  }
  auto public_key = keys->public_key_for(*kid);
  if (!public_key) {
    return std::unexpected(public_key.error());
  }
  crypto::VerifyAssertionOptions options;
  options.expected_audience = policy.expected_audience;
  options.expected_peer_san = call.peer_san;
  options.expected_issuer = policy.expected_issuer;
  options.now_epoch_seconds =
      now_epoch_seconds == 0 ? static_cast<std::int64_t>(std::time(nullptr)) : now_epoch_seconds;
  options.max_clock_skew_seconds = policy.max_clock_skew_seconds;
  options.max_ttl_seconds = policy.max_ttl_seconds;
  auto claims = crypto::verify_assertion(std::span<const std::uint8_t>{public_key->data(),
                                                                       public_key->size()},
                                         *assertion, options);
  if (!claims) {
    return std::unexpected(claims.error());
  }
  if (claims->peer_san != call.peer_san) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "assertion peer_san does not match verified mTLS peer SAN"));
  }
  call.claims = std::move(*claims);
  call.request_id = *request_id;
  call.traceparent = *traceparent;
  call.assertion_verified = true;
  return call;
}

auto CallAuthenticator::verify(const grpc::ServerContextBase& context, std::string_view method,
                               std::int64_t now_epoch_seconds) const -> Result<VerifiedCall> {
  const auto auth = context.auth_context();
  return verify_common(keys_, policy_, context.client_metadata(), auth.get(), method,
                       now_epoch_seconds);
}

auto CallAuthenticator::verify_auth_metadata(
    const grpc::AuthMetadataProcessor::InputMetadata& metadata,
    const grpc::AuthContext& auth_context,
    std::string_view method,
    std::int64_t now_epoch_seconds) const -> Result<VerifiedCall> {
  return verify_common(keys_, policy_, metadata, &auth_context, method, now_epoch_seconds);
}

AssertionAuthMetadataProcessor::AssertionAuthMetadataProcessor(
    std::shared_ptr<CallAuthenticator> authenticator)
    : authenticator_(std::move(authenticator)) {}

auto AssertionAuthMetadataProcessor::Process(const InputMetadata& auth_metadata,
                                             grpc::AuthContext* context,
                                             OutputMetadata* /*consumed_auth_metadata*/,
                                             OutputMetadata* /*response_metadata*/)
    -> grpc::Status {
  if (authenticator_ == nullptr) {
    return grpc::Status(grpc::StatusCode::UNAVAILABLE, "call authenticator is not configured");
  }
  if (context == nullptr) {
    return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "missing mTLS auth context");
  }
  auto method = metadata_value(auth_metadata, ":path");
  if (!method || method->empty()) {
    return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "missing gRPC :path metadata");
  }
  auto verified = authenticator_->verify_auth_metadata(auth_metadata, *context, *method);
  if (!verified) {
    return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, verified.error().message);
  }
  return grpc::Status::OK;
}

auto current_call() noexcept -> const VerifiedCall* { return thread_call().call; }

auto require_current_call() -> Result<VerifiedCall> {
  const auto* call = thread_call().call;
  if (call == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "no verified RPC context for this call"));
  }
  return *call;
}

AssertionServerInterceptorFactory::AssertionServerInterceptorFactory(
    std::shared_ptr<CallAuthenticator> authenticator)
    : authenticator_(std::move(authenticator)) {}

grpc::experimental::Interceptor* AssertionServerInterceptorFactory::CreateServerInterceptor(
    grpc::experimental::ServerRpcInfo* info) {
  if (authenticator_ == nullptr || info == nullptr) {
    return nullptr;
  }
  return new AssertionServerInterceptor(authenticator_, info);
}

StaticAssertionProvider::StaticAssertionProvider(std::string token, std::int64_t expires_at_epoch)
    : token_(std::move(token)), expires_at_epoch_(expires_at_epoch) {}

auto StaticAssertionProvider::acquire(const OutgoingCallOptions& options)
    -> Result<OutgoingAssertion> {
  static_cast<void>(options);
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  if (token_.empty() || expires_at_epoch_ <= now) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "static assertion is expired"));
  }
  return OutgoingAssertion{token_, expires_at_epoch_};
}

AuthAssertionProvider::AuthAssertionProvider(Options options)
    : options_(std::move(options)), deadline_(resolve_upstream_deadline(options_.rpc_deadline)) {}

auto AuthAssertionProvider::acquire(const OutgoingCallOptions& options) -> Result<OutgoingAssertion> {
  if (!options_.auth_channel) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "assertion provider has no auth channel"));
  }
  if (options.target_service.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "outgoing target_service is empty"));
  }
  if (options.subject.sub.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "assertion subject is empty"));
  }
  if (options_.ttl_seconds <= 0 || options_.ttl_seconds > crypto::MAX_ASSERTION_TTL_SECONDS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assertion TTL must be in [1, 300]"));
  }
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  const auto key = cache_key_for(options);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = cache_.find(key);
    if (it != cache_.end() &&
        it->second.expires_at_epoch - now > std::max<std::int64_t>(5, options_.ttl_seconds / 5)) {
      return OutgoingAssertion{it->second.token, it->second.expires_at_epoch};
    }
  }
  auto request_id = options.request_id.empty() ? generate_request_id()
                                               : Result<std::string>{options.request_id};
  if (!request_id) {
    return std::unexpected(request_id.error());
  }
  auto traceparent = options.traceparent.empty() ? generate_traceparent()
                                                 : Result<std::string>{options.traceparent};
  if (!traceparent) {
    return std::unexpected(traceparent.error());
  }
  auto actor_kind = proto_actor_kind(options.subject.actor_kind);
  if (!actor_kind) {
    return std::unexpected(actor_kind.error());
  }
  cms::v1::MintServiceAssertionRequest request;
  request.set_target_service(options.target_service);
  request.set_ttl_seconds(static_cast<std::int32_t>(options_.ttl_seconds));
  if (!options.subject.session_id.empty()) {
    request.set_session_id(options.subject.session_id);
  }
  if (!options.subject.credential_id.empty()) {
    request.set_credential_id(options.subject.credential_id);
  }
  auto* subject = request.mutable_subject();
  subject->set_kind(*actor_kind);
  subject->set_id(options.subject.sub);
  for (const auto& cap_name : options.subject.caps) {
    auto cap = proto_capability(cap_name);
    if (!cap) {
      return std::unexpected(cap.error());
    }
    subject->add_capabilities(*cap);
  }
  auto stub = cms::v1::AuthService::NewStub(options_.auth_channel);
  grpc::ClientContext context;
  context.set_deadline(std::chrono::system_clock::now() + deadline_);
  context.AddMetadata(std::string(METADATA_REQUEST_ID), *request_id);
  context.AddMetadata(std::string(METADATA_TRACEPARENT), *traceparent);
  cms::v1::MintServiceAssertionResponse response;
  const auto status = stub->MintServiceAssertion(&context, request, &response);
  if (!status.ok()) {
    // Upstream diagnostics stay out of caller-visible errors.
    const auto mapped = from_grpc_status(status);
    return std::unexpected(Error::make(mapped.code, "assertion mint failed"));
  }
  if (response.paseto_assertion().empty()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "auth returned an empty service assertion"));
  }
  const auto expires_at =
      response.expires_at().seconds() == 0 ? now + options_.ttl_seconds : response.expires_at().seconds();
  OutgoingAssertion minted{response.paseto_assertion(), expires_at};
  std::lock_guard<std::mutex> lock(mutex_);
  if (cache_.size() > 1024U) {
    cache_.clear();
  }
  cache_.insert_or_assign(key, Cached{minted.token, minted.expires_at_epoch});
  return minted;
}

auto stamp_outgoing_metadata(grpc::ClientContext& context, AssertionProvider& provider,
                             const OutgoingCallOptions& options) -> Result<void> {
  std::string token = options.precomputed_assertion;
  if (token.empty()) {
    auto acquired = provider.acquire(options);
    if (!acquired) {
      return std::unexpected(acquired.error());
    }
    token = std::move(acquired->token);
  }
  if (token.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "outgoing assertion token is empty"));
  }
  auto request_id = options.request_id.empty() ? generate_request_id()
                                               : Result<std::string>{options.request_id};
  if (!request_id) {
    return std::unexpected(request_id.error());
  }
  auto traceparent = options.traceparent.empty() ? generate_traceparent()
                                                 : Result<std::string>{options.traceparent};
  if (!traceparent) {
    return std::unexpected(traceparent.error());
  }
  context.AddMetadata(std::string(METADATA_ASSERTION), token);
  context.AddMetadata(std::string(METADATA_REQUEST_ID), *request_id);
  context.AddMetadata(std::string(METADATA_TRACEPARENT), *traceparent);
  return {};
}

AssertionClientInterceptorFactory::AssertionClientInterceptorFactory(
    std::shared_ptr<AssertionProvider> provider, OutgoingCallOptions default_call)
    : provider_(std::move(provider)), default_call_(std::move(default_call)) {}

grpc::experimental::Interceptor* AssertionClientInterceptorFactory::CreateClientInterceptor(
    grpc::experimental::ClientRpcInfo* info) {
  static_cast<void>(info);
  if (provider_ == nullptr) {
    return nullptr;
  }
  return new AssertionClientInterceptor(provider_, default_call_);
}

}  // namespace cms::rpc
