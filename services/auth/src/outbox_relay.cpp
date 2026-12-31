#include "outbox_relay.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <cms/db/outbox_store.hpp>

namespace cms::auth {
namespace {

struct ParsedUrl {
  std::string host;
  std::uint16_t port{4222};
  bool tls{true};
  std::string user;
  std::string password;
};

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

auto parse_url(std::string_view url) -> Result<ParsedUrl> {
  ParsedUrl out;
  std::string_view rest;
  if (url.starts_with("tls://")) {
    out.tls = true;
    rest = url.substr(6);
  } else if (url.starts_with("nats://")) {
    out.tls = false;
    rest = url.substr(7);
  } else {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMS_NATS_URL must use nats:// or tls://"));
  }
  const auto slash = rest.find('/');
  if (slash != std::string_view::npos) {
    if (slash + 1 != rest.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL must not carry a path"));
    }
    rest = rest.substr(0, slash);
  }
  const auto at = rest.rfind('@');
  if (at != std::string_view::npos) {
    const auto userinfo = rest.substr(0, at);
    rest = rest.substr(at + 1);
    const auto colon = userinfo.find(':');
    out.user = std::string(userinfo.substr(0, colon));
    if (colon != std::string_view::npos) {
      out.password = std::string(userinfo.substr(colon + 1));
    }
  }
  const auto colon = rest.rfind(':');
  std::string_view host = rest;
  if (colon != std::string_view::npos) {
    host = rest.substr(0, colon);
    const auto port_text = rest.substr(colon + 1);
    std::uint32_t port = 0;
    const auto [ptr, ec] =
        std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (ec != std::errc{} || ptr != port_text.data() + port_text.size() || port == 0 ||
        port > 65535U) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL port is invalid"));
    }
    out.port = static_cast<std::uint16_t>(port);
  }
  if (host.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL host is empty"));
  }
  out.host = std::string(host);
  return out;
}

auto read_password_file(const cms::rpc::EnvLookup& lookup) -> Result<std::string> {
  auto path = env_value(lookup, "CMS_NATS_PASSWORD_FILE");
  if (!path) {
    return std::string{};
  }
  std::ifstream in{*path, std::ios::binary};
  if (!in) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMS_NATS_PASSWORD_FILE is not readable"));
  }
  std::string value((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
    value.pop_back();
  }
  if (value.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_NATS_PASSWORD_FILE is empty"));
  }
  return value;
}

auto required_path(const cms::rpc::EnvLookup& lookup, std::string_view primary,
                   std::string_view fallback) -> Result<std::string> {
  if (auto value = env_value(lookup, primary)) {
    return *value;
  }
  if (auto value = env_value(lookup, fallback)) {
    return *value;
  }
  return std::unexpected(Error::make(
      ErrorCode::invalid_argument,
      std::string(primary) + " (or fallback " + std::string(fallback) + ") is required"));
}

auto to_uint8_payload(const std::vector<std::byte>& bytes) -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> out(bytes.size());
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    out[i] = static_cast<std::uint8_t>(bytes[i]);
  }
  return out;
}

}  // namespace

auto load_outbox_relay_config(const cms::rpc::EnvLookup& lookup) -> Result<OutboxRelayConfig> {
  auto url_text = env_value(lookup, "CMS_NATS_URL");
  if (!url_text) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL is required"));
  }
  auto parsed = parse_url(*url_text);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  OutboxRelayConfig config;
  config.nats.host = parsed->host;
  config.nats.port = parsed->port;
  config.nats.tls_enabled = parsed->tls;
  config.nats.require_tls = parsed->tls;
  config.nats.tls_first = false;
  auto ca = required_path(lookup, "CMS_NATS_CA_FILE", "CMS_MTLS_CA_FILE");
  if (!ca) {
    return std::unexpected(ca.error());
  }
  config.nats.tls_ca_file = *ca;
  auto cert = required_path(lookup, "CMS_NATS_CERT_FILE", "CMS_MTLS_CERT_FILE");
  if (!cert) {
    return std::unexpected(cert.error());
  }
  auto key = required_path(lookup, "CMS_NATS_KEY_FILE", "CMS_MTLS_KEY_FILE");
  if (!key) {
    return std::unexpected(key.error());
  }
  config.nats.tls_cert_file = *cert;
  config.nats.tls_key_file = *key;
  config.nats.tls_server_name = env_value(lookup, "CMS_NATS_SERVER_NAME").value_or(parsed->host);
  if (auto user = env_value(lookup, "CMS_NATS_USERNAME")) {
    config.nats.user = *user;
  } else {
    config.nats.user = parsed->user;
  }
  auto password = read_password_file(lookup);
  if (!password) {
    return std::unexpected(password.error());
  }
  std::string effective_password = *password;
  if (effective_password.empty()) {
    effective_password = parsed->password;
  }
  if (!effective_password.empty()) {
    setenv("CMS_NATS_PASSWORD", effective_password.c_str(), 1);
    config.nats.password_env_name = "CMS_NATS_PASSWORD";
  }
  config.nats.client_name = "cms-auth-outbox";
  if (auto valid = cms::bus::validate_nats_client_config(config.nats); !valid) {
    return std::unexpected(valid.error());
  }
  return config;
}

auto make_outbox_store_adapter(std::shared_ptr<db::PgPool> pool, std::string_view stream_name)
    -> cms::bus::OutboxStoreAdapter {
  cms::bus::OutboxStoreAdapter adapter;
  const std::string stream{stream_name};
  const std::shared_ptr<db::PgPool> shared_pool = std::move(pool);
  adapter.claim_due = [shared_pool, stream](std::int32_t batch_size)
      -> Result<std::vector<cms::bus::OutboxEntry>> {
    auto conn = shared_pool->acquire();
    if (!conn) {
      return std::unexpected(conn.error());
    }
    auto tx = db::PgTransaction::begin(*conn);
    if (!tx) {
      return std::unexpected(tx.error());
    }
    auto rows = db::OutboxStore::claim_due_leased(*tx, batch_size, 60);
    if (!rows) {
      return std::unexpected(rows.error());
    }
    auto committed = tx->commit();
    if (!committed) {
      return std::unexpected(committed.error());
    }
    std::vector<cms::bus::OutboxEntry> entries;
    entries.reserve(rows->size());
    for (const auto& row : *rows) {
      entries.push_back(cms::bus::OutboxEntry{
          .id = row.id,
          .stream_name = stream,
          .subject = row.subject,
          .proto_type = row.payload_proto_type,
          .payload = to_uint8_payload(row.payload_bytes),
          .request_id = row.request_id,
          .traceparent = row.traceparent,
          .attempts = row.attempts,
          .next_attempt_epoch_ms = 0,
          .last_error = row.last_error.value_or(""),
          .published = row.published_at.has_value(),
          .dead_lettered = false,
      });
    }
    return entries;
  };
  adapter.mark_published = [shared_pool](std::string_view id) -> Result<void> {
    auto conn = shared_pool->acquire();
    if (!conn) {
      return std::unexpected(conn.error());
    }
    auto tx = db::PgTransaction::begin(*conn);
    if (!tx) {
      return std::unexpected(tx.error());
    }
    auto marked = db::OutboxStore::mark_published(*tx, id);
    if (!marked) {
      return std::unexpected(marked.error());
    }
    auto committed = tx->commit();
    if (!committed) {
      return std::unexpected(committed.error());
    }
    return {};
  };
  adapter.record_failure = [shared_pool](std::string_view id, std::int64_t backoff_ms,
                                         std::string_view error_text) -> Result<void> {
    auto conn = shared_pool->acquire();
    if (!conn) {
      return std::unexpected(conn.error());
    }
    auto tx = db::PgTransaction::begin(*conn);
    if (!tx) {
      return std::unexpected(tx.error());
    }
    const std::int64_t backoff_seconds = std::max<std::int64_t>(1, (backoff_ms + 999) / 1000);
    auto failed = db::OutboxStore::record_failure(*tx, id, backoff_seconds, error_text);
    if (!failed) {
      return std::unexpected(failed.error());
    }
    auto committed = tx->commit();
    if (!committed) {
      return std::unexpected(committed.error());
    }
    return {};
  };
  return adapter;
}

}  // namespace cms::auth
