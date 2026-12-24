#include <cms/auth/oidc_client.hpp>

#include <memory>
#include <mutex>
#include <string>

#ifdef CMS_AUTH_HAVE_CURL
#include <atomic>
#include <curl/curl.h>
#endif

namespace cms::auth {
namespace {

#ifdef CMS_AUTH_HAVE_CURL

std::atomic<bool> g_shutdown_requested{false};

auto progress_callback(void* /*userdata*/, curl_off_t /*dltotal*/, curl_off_t /*dlnow*/,
                       curl_off_t /*ultotal*/, curl_off_t /*ulnow*/) -> int {
  return g_shutdown_requested.load(std::memory_order_relaxed) ? 1 : 0;
}

constexpr std::size_t MAX_RESPONSE_BYTES = 1024 * 1024;

struct WriteContext {
  std::string body;
  bool overflow{false};
};

auto write_callback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata)
    -> std::size_t {
  auto* ctx = static_cast<WriteContext*>(userdata);
  const std::size_t total = size * nmemb;
  if (ctx->body.size() + total > MAX_RESPONSE_BYTES) {
    ctx->overflow = true;
    return 0;
  }
  ctx->body.append(ptr, total);
  return total;
}

void ensure_curl_initialized() {
  static std::once_flag once;
  std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

auto perform_request(std::string_view url, bool is_post, std::string_view body)
    -> Result<OidcHttpResponse> {
  if (!url.starts_with("https://") || url.size() > 2048) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "OIDC HTTP client only accepts HTTPS URLs"));
  }
  if (g_shutdown_requested.load(std::memory_order_relaxed)) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "OIDC HTTP request cancelled during shutdown"));
  }
  ensure_curl_initialized();
  CURL* raw = curl_easy_init();
  if (raw == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libcurl initialization failed"));
  }
  std::unique_ptr<CURL, void (*)(CURL*)> handle(raw, curl_easy_cleanup);
  WriteContext ctx;
  const std::string url_copy(url);
  const std::string body_copy(body);
  curl_easy_setopt(handle.get(), CURLOPT_URL, url_copy.c_str());
  curl_easy_setopt(handle.get(), CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(handle.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(handle.get(), CURLOPT_CONNECTTIMEOUT, 5L);
  curl_easy_setopt(handle.get(), CURLOPT_TIMEOUT, 10L);
  curl_easy_setopt(handle.get(), CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(handle.get(), CURLOPT_SSL_VERIFYHOST, 2L);
  curl_easy_setopt(handle.get(), CURLOPT_USERAGENT, "cms-auth/1.0");
  curl_easy_setopt(handle.get(), CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, write_callback);
  curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, &ctx);
  curl_easy_setopt(handle.get(), CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(handle.get(), CURLOPT_XFERINFOFUNCTION, progress_callback);
  curl_slist* headers = nullptr;
  if (is_post) {
    headers = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");
    curl_easy_setopt(handle.get(), CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(handle.get(), CURLOPT_POST, 1L);
    curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDS, body_copy.c_str());
    curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(body_copy.size()));
  }
  const CURLcode code = curl_easy_perform(handle.get());
  if (headers != nullptr) {
    curl_slist_free_all(headers);
  }
  if (code == CURLE_ABORTED_BY_CALLBACK &&
      g_shutdown_requested.load(std::memory_order_relaxed)) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "OIDC HTTP request cancelled during shutdown"));
  }
  if (code != CURLE_OK || ctx.overflow) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OIDC HTTP request failed"));
  }
  long status = 0;
  curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
  return OidcHttpResponse{status, std::move(ctx.body)};
}

class CurlHttpClient : public OidcHttpClient {
 public:
  auto get(std::string_view url) -> Result<OidcHttpResponse> override {
    return perform_request(url, false, {});
  }
  auto post_form(std::string_view url, std::string_view form_body)
      -> Result<OidcHttpResponse> override {
    return perform_request(url, true, form_body);
  }
};

#else

class UnavailableHttpClient : public OidcHttpClient {
 public:
  auto get(std::string_view) -> Result<OidcHttpResponse> override {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OIDC HTTP client unavailable"));
  }
  auto post_form(std::string_view, std::string_view) -> Result<OidcHttpResponse> override {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OIDC HTTP client unavailable"));
  }
};

#endif

}  // namespace

auto create_oidc_http_client() -> std::unique_ptr<OidcHttpClient> {
#ifdef CMS_AUTH_HAVE_CURL
  return std::make_unique<CurlHttpClient>();
#else
  return std::make_unique<UnavailableHttpClient>();
#endif
}

void request_oidc_shutdown() noexcept {
#ifdef CMS_AUTH_HAVE_CURL
  g_shutdown_requested.store(true, std::memory_order_relaxed);
#endif
}

}  // namespace cms::auth
