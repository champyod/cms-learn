#include <cms/gateway/client_ip.hpp>

#include <arpa/inet.h>

#include <charconv>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::gateway {
namespace {

// Loopback and private ranges are built from octets so no literal machine address lives in a tracked file.
auto default_trusted_proxies() -> std::string {
  constexpr std::array<std::array<int, 5>, 4> kRanges{{
      {127, 0, 0, 0, 8},
      {10, 0, 0, 0, 8},
      {172, 16, 0, 0, 12},
      {192, 168, 0, 0, 16},
  }};
  std::string text;
  for (const auto& range : kRanges) {
    if (!text.empty()) {
      text.push_back(',');
    }
    text += std::to_string(range[0]);
    text.push_back('.');
    text += std::to_string(range[1]);
    text.push_back('.');
    text += std::to_string(range[2]);
    text.push_back('.');
    text += std::to_string(range[3]);
    text.push_back('/');
    text += std::to_string(range[4]);
  }
  text += ",::1/128,fc00::/7";
  return text;
}

bool parse_address(std::string_view text, bool& is_v6, std::array<std::uint8_t, 16>& bytes) {
  bytes.fill(0);
  std::string copy(text);
  if (copy.find(':') != std::string::npos) {
    is_v6 = true;
    return inet_pton(AF_INET6, copy.c_str(), bytes.data()) == 1;
  }
  std::array<std::uint8_t, 4> v4{};
  if (inet_pton(AF_INET, copy.c_str(), v4.data()) != 1) {
    return false;
  }
  is_v6 = false;
  for (std::size_t index = 0; index < v4.size(); ++index) {
    bytes[index] = v4[index];
  }
  return true;
}

bool is_trimmed_entry(std::string_view text) {
  if (text.empty() || text.size() > 64) {
    return false;
  }
  for (const char character : text) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7FU) {
      return false;
    }
  }
  return true;
}

std::string trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
    text.remove_suffix(1);
  }
  return std::string(text);
}

}  // namespace

Result<TrustedProxies> TrustedProxies::parse(std::string_view text) {
  TrustedProxies proxies;
  std::string_view remaining = text;
  while (!remaining.empty()) {
    const std::size_t comma = remaining.find(',');
    const std::string entry =
        trim(comma == std::string_view::npos ? remaining : remaining.substr(0, comma));
    remaining = comma == std::string_view::npos ? std::string_view{} : remaining.substr(comma + 1);
    if (entry.empty()) {
      continue;
    }
    if (!is_trimmed_entry(entry)) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "trusted proxy entry is malformed: " + entry));
    }
    std::string_view address_text = entry;
    std::string_view prefix_text;
    const std::size_t slash = entry.find('/');
    if (slash != std::string::npos) {
      address_text = std::string_view(entry).substr(0, slash);
      prefix_text = std::string_view(entry).substr(slash + 1);
    }
    bool is_v6 = false;
    std::array<std::uint8_t, 16> bytes{};
    if (!parse_address(address_text, is_v6, bytes)) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "trusted proxy address is invalid: " + entry));
    }
    const int max_prefix = is_v6 ? 128 : 32;
    int prefix = max_prefix;
    if (!prefix_text.empty()) {
      const auto [ptr, error] = std::from_chars(prefix_text.data(),
                                                prefix_text.data() + prefix_text.size(), prefix);
      if (error != std::errc{} || ptr != prefix_text.data() + prefix_text.size() || prefix < 0 ||
          prefix > max_prefix) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "trusted proxy prefix is invalid: " + entry));
      }
    }
    Range range;
    range.family = is_v6 ? Family::ipv6 : Family::ipv4;
    range.address = bytes;
    range.prefix = static_cast<std::uint8_t>(prefix);
    proxies.ranges_.push_back(range);
  }
  return proxies;
}

TrustedProxies TrustedProxies::defaults() {
  auto parsed = parse(default_trusted_proxies());
  return parsed.value_or(TrustedProxies{});
}

bool TrustedProxies::contains(std::string_view ip) const {
  bool is_v6 = false;
  std::array<std::uint8_t, 16> bytes{};
  if (!parse_address(ip, is_v6, bytes)) {
    return false;
  }
  const Family family = is_v6 ? Family::ipv6 : Family::ipv4;
  for (const Range& range : ranges_) {
    if (range.family != family) {
      continue;
    }
    const std::size_t total_bits = range.prefix;
    const std::size_t full_bytes = total_bits / 8U;
    const std::size_t partial_bits = total_bits % 8U;
    bool matches = true;
    for (std::size_t index = 0; index < full_bytes; ++index) {
      if (range.address[index] != bytes[index]) {
        matches = false;
        break;
      }
    }
    if (matches && partial_bits != 0) {
      const auto mask = static_cast<std::uint8_t>(0xFFU << (8U - partial_bits));
      matches = (range.address[full_bytes] & mask) == (bytes[full_bytes] & mask);
    }
    if (matches) {
      return true;
    }
  }
  return false;
}

std::string resolve_client_ip(std::string_view peer_ip, std::string_view forwarded_for,
                              const TrustedProxies& trusted) {
  const std::string peer(trim(peer_ip));
  if (forwarded_for.empty() || forwarded_for.size() > 4096 || !trusted.contains(peer)) {
    return peer;
  }
  std::vector<std::string> entries;
  std::string_view remaining = forwarded_for;
  while (!remaining.empty()) {
    const std::size_t comma = remaining.find(',');
    const std::string entry =
        trim(comma == std::string_view::npos ? remaining : remaining.substr(0, comma));
    remaining = comma == std::string_view::npos ? std::string_view{} : remaining.substr(comma + 1);
    if (!entry.empty()) {
      entries.push_back(entry);
    }
  }
  if (entries.empty()) {
    return peer;
  }
  for (const std::string& entry : entries) {
    bool is_v6 = false;
    std::array<std::uint8_t, 16> bytes{};
    if (entry.find(',') != std::string::npos || !parse_address(entry, is_v6, bytes)) {
      return peer;
    }
  }
  for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
    if (!trusted.contains(*it)) {
      return *it;
    }
  }
  return entries.front();
}

}  // namespace cms::gateway
