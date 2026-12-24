#include <cms/auth/san.hpp>

#include <array>

namespace cms::auth {
namespace {

constexpr std::array<std::string_view, 8> KNOWN_SERVICES{
    "gateway", "auth", "control", "bank", "classroom", "submission", "judge", "generator",
};

auto is_valid_service_text(std::string_view name) noexcept -> bool {
  if (name.empty() || name.size() > 32 || name.front() == '-' || name.back() == '-') {
    return false;
  }
  for (const char ch : name) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

}  // namespace

auto is_known_service_name(std::string_view service_name) noexcept -> bool {
  if (!is_valid_service_text(service_name)) {
    return false;
  }
  for (const auto known : KNOWN_SERVICES) {
    if (service_name == known) {
      return true;
    }
  }
  return false;
}

auto service_name_from_san(std::string_view peer_san) -> Result<std::string> {
  if (!peer_san.starts_with(SERVICE_SAN_PREFIX)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "peer SAN must use the cms-<service> form"));
  }
  const std::string_view name = peer_san.substr(SERVICE_SAN_PREFIX.size());
  if (!is_valid_service_text(name)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "malformed peer SAN"));
  }
  return std::string(name);
}

auto san_for_service(std::string_view service_name) -> Result<std::string> {
  if (!is_valid_service_text(service_name)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed service name"));
  }
  return std::string(SERVICE_SAN_PREFIX) + std::string(service_name);
}

auto normalize_assertion_audience(std::string_view audience) -> Result<std::string> {
  if (audience.starts_with(SERVICE_SAN_PREFIX)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion audience must be a bare service name"));
  }
  if (!is_known_service_name(audience)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "unknown assertion audience service"));
  }
  return std::string(audience);
}

}  // namespace cms::auth
