#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::generate::wire_detail {

enum class WireType : std::uint8_t { varint = 0, fixed64 = 1, length_delimited = 2, fixed32 = 5 };

inline auto append_varint(std::vector<std::uint8_t>& out, std::uint64_t value) -> void {
  while (value >= 0x80U) {
    out.push_back(static_cast<std::uint8_t>((value & 0x7FU) | 0x80U));
    value >>= 7U;
  }
  out.push_back(static_cast<std::uint8_t>(value));
}

inline auto append_key(std::vector<std::uint8_t>& out, std::uint32_t field, WireType type) -> void {
  append_varint(out, (static_cast<std::uint64_t>(field) << 3U) | static_cast<std::uint64_t>(type));
}

inline auto append_uint(std::vector<std::uint8_t>& out, std::uint32_t field, std::uint64_t value)
    -> void {
  append_key(out, field, WireType::varint);
  append_varint(out, value);
}

inline auto append_string(std::vector<std::uint8_t>& out, std::uint32_t field, std::string_view value)
    -> void {
  if (value.empty()) {
    return;
  }
  append_key(out, field, WireType::length_delimited);
  append_varint(out, value.size());
  out.insert(out.end(), value.begin(), value.end());
}

inline auto append_bytes(std::vector<std::uint8_t>& out, std::uint32_t field,
                         std::span<const std::uint8_t> value) -> void {
  append_key(out, field, WireType::length_delimited);
  append_varint(out, value.size());
  out.insert(out.end(), value.begin(), value.end());
}

inline auto append_timestamp(std::vector<std::uint8_t>& out, std::uint32_t field,
                             std::int64_t epoch_ms) -> void {
  if (epoch_ms <= 0) {
    return;
  }
  auto message = std::vector<std::uint8_t>{};
  const auto seconds = epoch_ms / 1000;
  const auto nanos = (epoch_ms % 1000) * 1000000;
  append_uint(message, 1, static_cast<std::uint64_t>(seconds));
  if (nanos != 0) {
    append_uint(message, 2, static_cast<std::uint64_t>(nanos));
  }
  append_bytes(out, field, message);
}

class Reader {
 public:
  explicit Reader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

  [[nodiscard]] auto empty() const -> bool { return position_ >= bytes_.size(); }

  [[nodiscard]] auto read_varint(std::uint64_t& value) -> Result<void> {
    value = 0;
    auto shift = 0U;
    while (position_ < bytes_.size()) {
      const auto byte = bytes_[position_++];
      value |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
      if ((byte & 0x80U) == 0) {
        return {};
      }
      shift += 7U;
      if (shift >= 64U) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "a protobuf varint runs past 64 bits"));
      }
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a protobuf varint is truncated"));
  }

  [[nodiscard]] auto read_key(std::uint32_t& field, WireType& type) -> Result<void> {
    auto raw = std::uint64_t{0};
    if (const auto read = read_varint(raw); !read) {
      return read;
    }
    const auto wire = static_cast<std::uint8_t>(raw & 0x7U);
    if (wire != 0 && wire != 1 && wire != 2 && wire != 5) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "a protobuf field carries an unknown wire type"));
    }
    field = static_cast<std::uint32_t>(raw >> 3U);
    type = static_cast<WireType>(wire);
    if (field == 0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "a protobuf field number is zero"));
    }
    return {};
  }

  [[nodiscard]] auto read_length_delimited(std::span<const std::uint8_t>& value) -> Result<void> {
    auto length = std::uint64_t{0};
    if (const auto read = read_varint(length); !read) {
      return read;
    }
    if (length > bytes_.size() - position_) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "a protobuf length-delimited field runs past the payload"));
    }
    value = bytes_.subspan(position_, static_cast<std::size_t>(length));
    position_ += static_cast<std::size_t>(length);
    return {};
  }

  [[nodiscard]] auto read_string(std::string& value) -> Result<void> {
    auto bytes = std::span<const std::uint8_t>{};
    if (const auto read = read_length_delimited(bytes); !read) {
      return read;
    }
    value.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return {};
  }

  [[nodiscard]] auto skip(WireType type) -> Result<void> {
    switch (type) {
      case WireType::varint: {
        auto ignored = std::uint64_t{0};
        return read_varint(ignored);
      }
      case WireType::fixed64:
      case WireType::fixed32: {
        const auto size = type == WireType::fixed64 ? std::size_t{8} : std::size_t{4};
        if (bytes_.size() - position_ < size) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "a protobuf fixed field is truncated"));
        }
        position_ += size;
        return {};
      }
      case WireType::length_delimited: {
        auto ignored = std::span<const std::uint8_t>{};
        return read_length_delimited(ignored);
      }
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a protobuf field carries an unknown wire type"));
  }

 private:
  std::span<const std::uint8_t> bytes_;
  std::size_t position_{0};
};

inline auto timestamp_to_ms(std::span<const std::uint8_t> bytes) -> Result<std::int64_t> {
  auto reader = Reader{bytes};
  auto seconds = std::int64_t{0};
  auto nanos = std::int64_t{0};
  while (!reader.empty()) {
    auto field = std::uint32_t{0};
    auto type = WireType::varint;
    if (const auto key = reader.read_key(field, type); !key) {
      return std::unexpected(key.error());
    }
    if (field == 1 && type == WireType::varint) {
      auto raw = std::uint64_t{0};
      if (const auto read = reader.read_varint(raw); !read) {
        return std::unexpected(read.error());
      }
      if (raw > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
          raw > 253402300799ULL) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "a protobuf timestamp seconds value is out of range"));
      }
      seconds = static_cast<std::int64_t>(raw);
    } else if (field == 2 && type == WireType::varint) {
      auto raw = std::uint64_t{0};
      if (const auto read = reader.read_varint(raw); !read) {
        return std::unexpected(read.error());
      }
      if (raw > 999999999ULL) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "a protobuf timestamp nanos value is out of range"));
      }
      nanos = static_cast<std::int64_t>(raw);
    } else if (const auto skipped = reader.skip(type); !skipped) {
      return std::unexpected(skipped.error());
    }
  }
  return seconds * 1000 + nanos / 1000000;
}

inline auto timestamp_field(const std::vector<std::uint8_t>& payload, std::uint32_t wanted)
    -> Result<std::int64_t> {
  auto reader = Reader{payload};
  auto value = std::int64_t{0};
  while (!reader.empty()) {
    auto field = std::uint32_t{0};
    auto type = WireType::varint;
    if (const auto key = reader.read_key(field, type); !key) {
      return std::unexpected(key.error());
    }
    if (type == WireType::length_delimited) {
      auto bytes = std::span<const std::uint8_t>{};
      if (const auto read = reader.read_length_delimited(bytes); !read) {
        return std::unexpected(read.error());
      }
      if (field == wanted) {
        const auto parsed = timestamp_to_ms(bytes);
        if (!parsed) {
          return std::unexpected(parsed.error());
        }
        value = *parsed;
      }
    } else if (const auto skipped = reader.skip(type); !skipped) {
      return std::unexpected(skipped.error());
    }
  }
  return value;
}

}  // namespace cms::generate::wire_detail
