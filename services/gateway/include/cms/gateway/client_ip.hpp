#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::gateway {

/// @brief Reverse-proxy address allowlist used to decide whether X-Forwarded-For is trusted.
class TrustedProxies {
 public:
  /// @brief Parses a comma-separated list of IP addresses or CIDR ranges.
  /// @param text Trusted proxy list; an empty list trusts no proxy.
  /// @return Parsed allowlist or invalid_argument naming the bad entry.
  [[nodiscard]] static Result<TrustedProxies> parse(std::string_view text);

  /// @brief Loopback and private-network ranges used when no override is configured.
  [[nodiscard]] static TrustedProxies defaults();

  /// @brief Returns true when @p ip is a valid address covered by the allowlist.
  [[nodiscard]] bool contains(std::string_view ip) const;

  /// @brief Returns true when no range is configured.
  [[nodiscard]] bool empty() const { return ranges_.empty(); }

 private:
  enum class Family : std::uint8_t { ipv4, ipv6 };

  struct Range {
    Family family{Family::ipv4};
    std::array<std::uint8_t, 16> address{};
    std::uint8_t prefix{0};
  };

  std::vector<Range> ranges_;
};

/// @brief Resolves the client address from the peer address and X-Forwarded-For header.
/// @param peer_ip Immediate TCP peer address.
/// @param forwarded_for X-Forwarded-For header value, or empty when absent.
/// @param trusted Configured trusted reverse proxies.
/// @return The forwarded client address when the peer is trusted and the header is valid;
///         otherwise the peer address.
[[nodiscard]] std::string resolve_client_ip(std::string_view peer_ip,
                                            std::string_view forwarded_for,
                                            const TrustedProxies& trusted);

}  // namespace cms::gateway
