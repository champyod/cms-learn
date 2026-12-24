#include <cms/gateway/csp.hpp>

namespace cms::gateway {

std::vector<Header> base_security_headers() {
  return {
      Header{"X-Content-Type-Options", "nosniff"},
      Header{"Referrer-Policy", std::string(REFERRER_POLICY)},
      Header{"X-Frame-Options", "DENY"},
      Header{"Permissions-Policy", std::string(PERMISSIONS_POLICY)},
      Header{"Strict-Transport-Security", std::string(HSTS_VALUE)},
      Header{"Cross-Origin-Opener-Policy", "same-origin"},
  };
}

std::vector<Header> html_security_headers() {
  std::vector<Header> headers = base_security_headers();
  headers.push_back(Header{"Content-Security-Policy", std::string(CSP_STRICT)});
  headers.push_back(Header{"Cache-Control", "no-store"});
  return headers;
}

std::vector<Header> api_security_headers() {
  std::vector<Header> headers = base_security_headers();
  headers.push_back(Header{"Content-Security-Policy", "default-src 'none'; frame-ancestors 'none'"});
  headers.push_back(Header{"Cache-Control", "no-store"});
  return headers;
}

std::vector<Header> static_security_headers() {
  std::vector<Header> headers = base_security_headers();
  headers.push_back(Header{"Cache-Control", "public, max-age=300"});
  return headers;
}

std::vector<Header> sse_headers() {
  std::vector<Header> headers = html_security_headers();
  for (Header& header : headers) {
    if (header.name == "Cache-Control") {
      header.value = "no-cache, no-transform";
    }
  }
  headers.push_back(Header{"X-Accel-Buffering", "no"});
  return headers;
}

}  // namespace cms::gateway
