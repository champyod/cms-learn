#include <cms/auth/cbor.hpp>

#include <array>
#include <cstddef>
#include <cstring>

namespace cms::auth {
namespace {

constexpr std::size_t MAX_CBOR_DEPTH = 16;
constexpr std::uint8_t FLAG_ATTESTED_CREDENTIAL_DATA = 0x40U;
constexpr std::size_t MIN_AUTH_DATA_BYTES = 37;
constexpr std::string_view ACCEPTED_ATTESTATION_FORMAT = "none";

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

class Reader {
 public:
  explicit Reader(std::span<const std::uint8_t> data) : data_(data) {}

  [[nodiscard]] auto position() const noexcept -> std::size_t { return pos_; }

  struct Header {
    std::uint8_t major{0};
    std::uint64_t value{0};
  };

  auto read_header() -> Result<Header> {
    if (pos_ >= data_.size()) {
      return std::unexpected(invalid("truncated CBOR item"));
    }
    const std::uint8_t initial = data_[pos_++];
    const std::uint8_t major = static_cast<std::uint8_t>(initial >> 5U);
    const std::uint8_t addl = static_cast<std::uint8_t>(initial & 0x1FU);
    Header header{major, 0};
    if (addl < 24) {
      header.value = addl;
      return header;
    }
    if (addl > 27) {
      return std::unexpected(invalid("unsupported CBOR additional information"));
    }
    const std::size_t bytes = static_cast<std::size_t>(1U << (addl - 24U));
    if (pos_ + bytes > data_.size()) {
      return std::unexpected(invalid("truncated CBOR length"));
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes; ++i) {
      value = (value << 8U) | data_[pos_ + i];
    }
    pos_ += bytes;
    header.value = value;
    return header;
  }

  auto read_bytes() -> Result<std::vector<std::uint8_t>> {
    auto header = read_header();
    if (!header) {
      return std::unexpected(header.error());
    }
    if (header->major != 2) {
      return std::unexpected(invalid("expected CBOR byte string"));
    }
    if (header->value > data_.size() - pos_) {
      return std::unexpected(invalid("truncated CBOR byte string"));
    }
    const auto start = data_.begin() + static_cast<std::ptrdiff_t>(pos_);
    std::vector<std::uint8_t> out(start, start + static_cast<std::ptrdiff_t>(header->value));
    pos_ += static_cast<std::size_t>(header->value);
    return out;
  }

  auto read_text() -> Result<std::string> {
    auto header = read_header();
    if (!header) {
      return std::unexpected(header.error());
    }
    if (header->major != 3) {
      return std::unexpected(invalid("expected CBOR text string"));
    }
    if (header->value > data_.size() - pos_) {
      return std::unexpected(invalid("truncated CBOR text string"));
    }
    std::string out(reinterpret_cast<const char*>(data_.data() + pos_),
                    static_cast<std::size_t>(header->value));
    pos_ += static_cast<std::size_t>(header->value);
    return out;
  }

  auto skip_item(std::size_t depth = 0) -> Result<void> {
    if (depth > MAX_CBOR_DEPTH) {
      return std::unexpected(invalid("CBOR nesting exceeds limit"));
    }
    auto header = read_header();
    if (!header) {
      return std::unexpected(header.error());
    }
    if (header->major == 2 || header->major == 3) {
      if (header->value > data_.size() - pos_) {
        return std::unexpected(invalid("truncated CBOR string"));
      }
      pos_ += static_cast<std::size_t>(header->value);
      return {};
    }
    std::uint64_t children = 0;
    if (header->major == 4) {
      children = header->value;
    } else if (header->major == 5) {
      children = header->value * 2U;
    } else if (header->major == 6) {
      children = 1;
    } else if (header->major > 7) {
      return std::unexpected(invalid("unsupported CBOR major type"));
    }
    for (std::uint64_t i = 0; i < children; ++i) {
      if (auto res = skip_item(depth + 1); !res) {
        return res;
      }
    }
    return {};
  }

 private:
  std::span<const std::uint8_t> data_;
  std::size_t pos_{0};
};

struct AttestationObjectFields {
  std::string fmt;
  std::vector<std::uint8_t> auth_data;
  bool has_fmt{false};
  bool has_auth_data{false};
};

auto extract_attestation_fields(std::span<const std::uint8_t> cbor)
    -> Result<AttestationObjectFields> {
  Reader top(cbor);
  auto map_header = top.read_header();
  if (!map_header || map_header->major != 5) {
    return std::unexpected(invalid("attestationObject must be a CBOR map"));
  }
  AttestationObjectFields fields;
  for (std::uint64_t i = 0; i < map_header->value; ++i) {
    auto key = top.read_text();
    if (!key) {
      return std::unexpected(key.error());
    }
    if (*key == "fmt") {
      if (fields.has_fmt) {
        return std::unexpected(invalid("duplicate fmt key in attestationObject"));
      }
      auto fmt = top.read_text();
      if (!fmt) {
        return std::unexpected(fmt.error());
      }
      fields.fmt = std::move(*fmt);
      fields.has_fmt = true;
    } else if (*key == "authData") {
      if (fields.has_auth_data) {
        return std::unexpected(invalid("duplicate authData key in attestationObject"));
      }
      auto bytes = top.read_bytes();
      if (!bytes) {
        return std::unexpected(bytes.error());
      }
      fields.auth_data = std::move(*bytes);
      fields.has_auth_data = true;
    } else if (auto skipped = top.skip_item(); !skipped) {
      return std::unexpected(skipped.error());
    }
  }
  if (!fields.has_fmt) {
    return std::unexpected(invalid("attestationObject missing fmt"));
  }
  if (!fields.has_auth_data) {
    return std::unexpected(invalid("attestationObject missing authData"));
  }
  return fields;
}

auto check_attestation_format(std::string_view fmt) -> Result<void> {
  if (fmt == ACCEPTED_ATTESTATION_FORMAT) {
    return {};
  }
  return std::unexpected(invalid("unsupported attestationObject fmt '" + std::string(fmt) +
                                 "'; only 'none' is accepted"));
}

auto parse_auth_data(std::span<const std::uint8_t> raw) -> Result<AttestationAuthData> {
  if (raw.size() < MIN_AUTH_DATA_BYTES + 18) {
    return std::unexpected(invalid("authenticator data too short for attested credentials"));
  }
  AttestationAuthData out;
  out.raw.assign(raw.begin(), raw.end());
  out.flags = raw[32];
  if ((out.flags & FLAG_ATTESTED_CREDENTIAL_DATA) == 0U) {
    return std::unexpected(invalid("authenticator data lacks attested credential data"));
  }
  out.sign_count = static_cast<std::int64_t>(
      (static_cast<std::uint32_t>(raw[33]) << 24U) | (static_cast<std::uint32_t>(raw[34]) << 16U) |
      (static_cast<std::uint32_t>(raw[35]) << 8U) | static_cast<std::uint32_t>(raw[36]));
  const std::size_t len_pos = 37 + 16;
  const std::size_t cred_len = (static_cast<std::size_t>(raw[len_pos]) << 8U) |
                               static_cast<std::size_t>(raw[len_pos + 1]);
  if (cred_len == 0 || cred_len > 1023) {
    return std::unexpected(invalid("attested credential ID length out of range"));
  }
  const std::size_t cred_start = len_pos + 2;
  if (cred_start + cred_len >= raw.size()) {
    return std::unexpected(invalid("attested credential data truncated"));
  }
  out.credential_id.assign(raw.begin() + static_cast<std::ptrdiff_t>(cred_start),
                           raw.begin() + static_cast<std::ptrdiff_t>(cred_start + cred_len));
  const std::size_t cose_start = cred_start + cred_len;
  Reader cose_reader(raw.subspan(cose_start));
  if (auto skipped = cose_reader.skip_item(); !skipped) {
    return std::unexpected(skipped.error());
  }
  if (cose_reader.position() == 0) {
    return std::unexpected(invalid("empty credential public key"));
  }
  const auto cose_end = cose_start + cose_reader.position();
  out.public_key_cose.assign(raw.begin() + static_cast<std::ptrdiff_t>(cose_start),
                             raw.begin() + static_cast<std::ptrdiff_t>(cose_end));
  return out;
}

}  // namespace

auto parse_attestation_object(std::span<const std::uint8_t> cbor)
    -> Result<AttestationAuthData> {
  auto fields = extract_attestation_fields(cbor);
  if (!fields) {
    return std::unexpected(fields.error());
  }
  if (auto format = check_attestation_format(fields->fmt); !format) {
    return std::unexpected(format.error());
  }
  return parse_auth_data(fields->auth_data);
}

}  // namespace cms::auth
