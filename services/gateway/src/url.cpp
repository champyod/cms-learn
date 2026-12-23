#include <cms/gateway/url.hpp>

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace cms::gateway {
namespace {

constexpr char HEX_DIGITS[] = "0123456789ABCDEF";

bool is_unreserved(char character) {
  return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
         (character >= '0' && character <= '9') || character == '-' || character == '_' ||
         character == '.' || character == '~';
}

bool is_token_character(char character) {
  if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
      (character >= '0' && character <= '9')) {
    return true;
  }
  constexpr std::string_view EXTRA = "!#$%&'*+-.^_`|~";
  return EXTRA.find(character) != std::string_view::npos;
}

}  // namespace

std::string url_encode(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char character : text) {
    if (is_unreserved(character)) {
      out.push_back(character);
      continue;
    }
    const auto byte = static_cast<unsigned int>(static_cast<unsigned char>(character));
    out.push_back('%');
    out.push_back(HEX_DIGITS[(byte >> 4U) & 0x0fU]);
    out.push_back(HEX_DIGITS[byte & 0x0fU]);
  }
  return out;
}

std::string safe_local_path_value(std::string_view next, std::string_view fallback) {
  if (next.empty() || next.front() != '/' || (next.size() > 1 && next[1] == '/')) {
    return std::string(fallback);
  }
  for (const char character : next) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7fU || character == '\\') {
      return std::string(fallback);
    }
  }
  std::size_t start = 0;
  while (start <= next.size()) {
    const std::size_t slash = next.find('/', start);
    const std::string_view segment =
        slash == std::string_view::npos ? next.substr(start) : next.substr(start, slash - start);
    if (segment == ".." || segment == ".") {
      return std::string(fallback);
    }
    if (slash == std::string_view::npos) {
      break;
    }
    start = slash + 1;
  }
  return std::string(next);
}

bool is_safe_path_segment(std::string_view segment) {
  if (segment.empty() || segment.size() > 256 || segment == "." || segment == "..") {
    return false;
  }
  for (const char character : segment) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7fU || character == '/' || character == '\\') {
      return false;
    }
  }
  return true;
}

bool is_safe_header_name(std::string_view name) {
  if (name.empty() || name.size() > 128) {
    return false;
  }
  for (const char character : name) {
    if (!is_token_character(character)) {
      return false;
    }
  }
  return true;
}

bool is_safe_header_value(std::string_view value) {
  if (value.size() > 8192) {
    return false;
  }
  for (const char character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte < 0x20U || byte == 0x7fU) {
      return false;
    }
  }
  return true;
}

void append_response_header(Response& response, std::string name, std::string value) {
  if (!is_safe_header_name(name) || !is_safe_header_value(value)) {
    throw std::invalid_argument("unsafe response header");
  }
  response.headers.push_back(Header{std::move(name), std::move(value)});
}

}  // namespace cms::gateway
