#include "flow_util.hpp"

#include <algorithm>
#include <array>
#include <charconv>

#include <sodium.h>

#include <cms/auth/actor_kind.hpp>
#include <cms/auth/uuid.hpp>

namespace cms::auth::detail {

auto ascii_lower(std::string_view text) -> std::string {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return out;
}

auto trim_copy(std::string_view text) -> std::string {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
                           text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return std::string(text);
}

auto is_blank(std::string_view text) noexcept -> bool {
  return std::all_of(text.begin(), text.end(),
                     [](unsigned char ch) { return std::isspace(ch) != 0; });
}

auto parse_pg_text_array(std::string_view text) -> std::vector<std::string> {
  std::vector<std::string> out;
  if (text.size() < 2 || text.front() != '{' || text.back() != '}') {
    return out;
  }
  std::size_t pos = 1;
  const std::size_t end = text.size() - 1;
  while (pos < end) {
    while (pos < end && text[pos] == ' ') {
      ++pos;
    }
    std::string item;
    bool quoted = false;
    if (pos < end && text[pos] == '"') {
      quoted = true;
      ++pos;
    }
    while (pos < end) {
      const char ch = text[pos];
      if (quoted) {
        if (ch == '\\' && pos + 1 < end) {
          item.push_back(text[pos + 1]);
          pos += 2;
          continue;
        }
        if (ch == '"') {
          quoted = false;
          ++pos;
          continue;
        }
        item.push_back(ch);
        ++pos;
      } else {
        if (ch == ',') {
          break;
        }
        item.push_back(ch);
        ++pos;
      }
    }
    out.push_back(std::move(item));
    if (pos < end && text[pos] == ',') {
      ++pos;
    }
  }
  return out;
}

auto parse_int64_text(std::string_view text) -> Result<std::int64_t> {
  std::int64_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc() || ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid integer column text"));
  }
  return value;
}

auto constant_time_equal(std::string_view lhs, std::string_view rhs) noexcept -> bool {
  if (lhs.size() != rhs.size()) {
    return false;
  }
  return lhs.empty() || sodium_memcmp(lhs.data(), rhs.data(), lhs.size()) == 0;
}

auto normalized_email_hash(std::string_view email) -> std::string {
  const std::string normalized = ascii_lower(trim_copy(email));
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(normalized.data()),
                     normalized.size());
  constexpr std::array<char, 16> HEX{'0', '1', '2', '3', '4', '5', '6', '7',
                                     '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  std::string out;
  out.reserve(digest.size() * 2U);
  for (const unsigned char byte : digest) {
    const std::uint32_t value = byte;
    out.push_back(HEX[(value >> 4U) & 0x0FU]);
    out.push_back(HEX[value & 0x0FU]);
  }
  return out;
}

auto principal_from_row(const db::PgResult& res, int row) -> Result<ResolvedPrincipal> {
  ResolvedPrincipal out;
  out.principal_id = std::string(res.text(row, 0));
  const auto kind = actor_kind_for_principal(res.text(row, 1));
  const auto cap_names = parse_pg_text_array(res.text(row, 6));
  auto caps = authz::parse_capability_mask(cap_names);
  if (kind == authz::ActorKind::unspecified || !caps) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt principal row"));
  }
  out.kind = kind;
  out.capabilities = *caps;
  out.email = std::string(res.text(row, 2));
  out.display_name = std::string(res.text(row, 3));
  out.status = std::string(res.text(row, 4));
  out.preferred_locale = std::string(res.text(row, 5));
  return out;
}

auto load_principal(db::PgTransaction& tx, std::string_view principal_id)
    -> Result<ResolvedPrincipal> {
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  constexpr std::string_view sql =
      "SELECT id::text, kind, email, display_name, status, preferred_locale,"
      "       capabilities::text"
      " FROM principals WHERE id = $1::uuid";
  const std::array<db::PgParam, 1> params{db::PgParam::text(principal_id)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::not_found, "principal not found"));
  }
  return principal_from_row(*res, 0);
}

}  // namespace cms::auth::detail
