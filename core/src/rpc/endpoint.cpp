#include <cms/rpc/endpoint.hpp>

#include <cstddef>
#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::rpc {
namespace {

constexpr std::size_t MAX_TARGET_LENGTH = 255;
constexpr std::string_view HTTPS_SCHEME = "https";
constexpr std::string_view HTTP_SCHEME = "http";

auto is_space_or_control(char character) -> bool {
  const auto byte = static_cast<unsigned char>(character);
  return byte <= 0x20U || byte == 0x7FU;
}

auto invalid_endpoint(std::string_view message) -> Result<std::string> {
  return std::unexpected(Error::make(ErrorCode::invalid_argument, message));
}

}  // namespace

auto endpoint_to_target(std::string_view endpoint) -> Result<std::string> {
  if (endpoint.empty()) {
    return invalid_endpoint("service endpoint is empty");
  }
  for (const char character : endpoint) {
    if (is_space_or_control(character)) {
      return invalid_endpoint("service endpoint contains whitespace or control bytes");
    }
  }
  std::string_view authority = endpoint;
  if (const auto scheme_end = endpoint.find("://"); scheme_end != std::string_view::npos) {
    const auto scheme = endpoint.substr(0, scheme_end);
    if (scheme != HTTPS_SCHEME && scheme != HTTP_SCHEME) {
      return invalid_endpoint("service endpoint scheme must be http or https");
    }
    authority = endpoint.substr(scheme_end + 3);
  }
  if (authority.find('@') != std::string_view::npos) {
    return invalid_endpoint("service endpoint must not carry userinfo");
  }
  if (authority.find('?') != std::string_view::npos ||
      authority.find('#') != std::string_view::npos) {
    return invalid_endpoint("service endpoint must not carry a query or fragment");
  }
  if (const auto slash = authority.find('/'); slash != std::string_view::npos) {
    if (slash + 1 != authority.size()) {
      return invalid_endpoint("service endpoint must not carry a path");
    }
    authority = authority.substr(0, slash);
  }
  if (authority.empty() || authority.front() == ':') {
    return invalid_endpoint("service endpoint host is empty or malformed");
  }
  if (authority.size() > MAX_TARGET_LENGTH) {
    return invalid_endpoint("service endpoint host is too long");
  }
  return std::string{authority};
}

}  // namespace cms::rpc
