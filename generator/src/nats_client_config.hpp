#pragma once

#include <charconv>

#include <cms/bus/nats_bus.hpp>
#include <cms/error.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/nats_wire.hpp>

namespace cms::generate {

inline auto make_nats_client_config(const ModelConfig& config)
    -> Result<cms::bus::NatsClientConfig> {
  auto nats = parse_nats_url(config.nats_url, "cms-generator-worker");
  if (!nats) {
    return std::unexpected(nats.error());
  }
  auto out = cms::bus::NatsClientConfig{};
  out.host = nats->host;
  auto port = 0;
  const auto parsed = std::from_chars(nats->port.data(), nats->port.data() + nats->port.size(), port);
  if (parsed.ec != std::errc{} || parsed.ptr != nats->port.data() + nats->port.size() || port <= 0 ||
      port > 65535) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS port is malformed"));
  }
  out.port = static_cast<std::uint16_t>(port);
  out.tls_enabled = nats->tls_enabled;
  out.require_tls = nats->tls_enabled;
  out.tls_ca_file = config.nats_ca_file.empty() ? config.mtls_ca_file : config.nats_ca_file;
  out.tls_cert_file = config.mtls_cert_file;
  out.tls_key_file = config.mtls_key_file;
  out.tls_server_name = "nats";
  out.client_name = "cms-generator-worker";
  return out;
}

}  // namespace cms::generate
