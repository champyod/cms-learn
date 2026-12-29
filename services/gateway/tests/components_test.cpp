#include <cms/gateway/api.hpp>
#include <cms/gateway/backend.hpp>
#include <cms/gateway/client_ip.hpp>
#include <cms/gateway/components.hpp>
#include <cms/gateway/csp.hpp>
#include <cms/gateway/fakes.hpp>
#include <cms/gateway/html.hpp>
#include <cms/gateway/judge_bridge.hpp>
#include <cms/gateway/json.hpp>
#include <cms/gateway/messages.hpp>
#include <cms/gateway/task_cache.hpp>
#include <cms/gateway/pages.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/gateway/sse.hpp>
#include <cms/gateway/url.hpp>
#include <cms/gateway/worker_pool.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

using cms::gateway::FakeBackend;
using cms::gateway::GatewayConfig;
using cms::gateway::GatewayRouter;
using cms::gateway::Header;
using cms::gateway::Request;
using cms::gateway::Response;

bool contains(std::string_view text, std::string_view needle) {
  return text.find(needle) != std::string_view::npos;
}

int count_of(std::string_view text, std::string_view needle) {
  int count = 0;
  std::size_t position = 0;
  while ((position = text.find(needle, position)) != std::string_view::npos) {
    ++count;
    position += needle.size();
  }
  return count;
}

std::vector<std::string> headers_named(const Response& response, std::string_view name) {
  std::vector<std::string> values;
  for (const Header& header : response.headers) {
    if (header.name.size() == name.size() &&
        std::equal(header.name.begin(), header.name.end(), name.begin(),
                   [](char left, char right) {
                     const auto lower = [](char c) {
                       return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
                     };
                     return lower(left) == lower(right);
                   })) {
      values.push_back(header.value);
    }
  }
  return values;
}

std::string header_of(const Response& response, std::string_view name) {
  const auto values = headers_named(response, name);
  return values.empty() ? std::string() : values.front();
}

bool header_contains(const Response& response, std::string_view name, std::string_view needle) {
  for (const std::string& value : headers_named(response, name)) {
    if (contains(value, needle)) {
      return true;
    }
  }
  return false;
}

bool only_external_scripts(std::string_view body) {
  std::size_t position = 0;
  while ((position = body.find("<script", position)) != std::string_view::npos) {
    if (body.substr(position).rfind("<script src=\"/static/", 0) != 0) {
      return false;
    }
    position += 7;
  }
  return true;
}

bool tag_has_attribute_kind(std::string_view body, bool check_style, bool check_handlers) {
  std::size_t position = 0;
  while ((position = body.find('<', position)) != std::string_view::npos) {
    const std::size_t end = body.find('>', position + 1);
    if (end == std::string_view::npos) {
      return false;
    }
    const std::string_view tag = body.substr(position, end - position + 1);
    if (tag.size() > 1 && (tag[1] == '/' || tag[1] == '!' || tag[1] == '?')) {
      position = end + 1;
      continue;
    }
    std::size_t cursor = 1;
    while (cursor < tag.size() && tag[cursor] != ' ' && tag[cursor] != '\t' &&
           tag[cursor] != '\n' && tag[cursor] != '\r' && tag[cursor] != '>' &&
           tag[cursor] != '/') {
      ++cursor;
    }
    while (cursor < tag.size()) {
      while (cursor < tag.size() &&
             (tag[cursor] == ' ' || tag[cursor] == '\t' || tag[cursor] == '\n' ||
              tag[cursor] == '\r' || tag[cursor] == '/')) {
        ++cursor;
      }
      if (cursor >= tag.size() || tag[cursor] == '>') {
        break;
      }
      const std::size_t name_start = cursor;
      while (cursor < tag.size() && tag[cursor] != ' ' && tag[cursor] != '\t' &&
             tag[cursor] != '\n' && tag[cursor] != '\r' && tag[cursor] != '=' &&
             tag[cursor] != '>' && tag[cursor] != '/') {
        ++cursor;
      }
      std::string name(tag.substr(name_start, cursor - name_start));
      std::transform(name.begin(), name.end(), name.begin(), [](char character) {
        return character >= 'A' && character <= 'Z'
                   ? static_cast<char>(character - 'A' + 'a')
                   : character;
      });
      if ((check_style && name == "style") ||
          (check_handlers && name.size() > 2 && name.rfind("on", 0) == 0)) {
        return false;
      }
      while (cursor < tag.size() &&
             (tag[cursor] == ' ' || tag[cursor] == '\t' || tag[cursor] == '\n' ||
              tag[cursor] == '\r')) {
        ++cursor;
      }
      if (cursor < tag.size() && tag[cursor] == '=') {
        ++cursor;
        while (cursor < tag.size() && (tag[cursor] == ' ' || tag[cursor] == '\t')) {
          ++cursor;
        }
        if (cursor < tag.size() && (tag[cursor] == '"' || tag[cursor] == '\'')) {
          const char quote = tag[cursor++];
          while (cursor < tag.size() && tag[cursor] != quote) {
            ++cursor;
          }
        } else {
          while (cursor < tag.size() && tag[cursor] != ' ' && tag[cursor] != '\t' &&
                 tag[cursor] != '\r' && tag[cursor] != '\n' && tag[cursor] != '>') {
            ++cursor;
          }
        }
      }
    }
    position = end + 1;
  }
  return true;
}

bool no_inline_style(std::string_view body) {
  return tag_has_attribute_kind(body, true, false);
}

bool no_event_handlers(std::string_view body) {
  return tag_has_attribute_kind(body, false, true);
}

std::string read_file(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

bool file_exists(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  return input.good();
}

std::vector<std::string> asset_refs(std::string_view body) {
  std::vector<std::string> refs;
  for (const std::string_view attribute : {"src=\"", "href=\""}) {
    std::size_t position = 0;
    while ((position = body.find(attribute, position)) != std::string_view::npos) {
      const std::size_t start = position + attribute.size();
      const std::size_t end = body.find('"', start);
      if (end == std::string_view::npos) {
        break;
      }
      const std::string value(body.substr(start, end - start));
      if (value.rfind("/static/", 0) == 0 || value.rfind("/fonts/", 0) == 0) {
        refs.push_back(value);
      }
      position = end + 1;
    }
  }
  return refs;
}

std::vector<std::string> listened_htmx_events(std::string_view script) {
  std::vector<std::string> names;
  std::size_t position = 0;
  while ((position = script.find("htmx:", position)) != std::string_view::npos) {
    std::size_t end = position + 5;
    while (end < script.size() &&
           ((script[end] >= 'a' && script[end] <= 'z') ||
            (script[end] >= 'A' && script[end] <= 'Z'))) {
      ++end;
    }
    const std::string name(script.substr(position, end - position));
    if (std::find(names.begin(), names.end(), name) == names.end()) {
      names.push_back(name);
    }
    position = end;
  }
  return names;
}

Header cookie(std::string token = "test-session") {
  return Header{"Cookie", "__Host-cms_session=" + std::move(token)};
}

Header origin() { return Header{"Origin", "https://cms.example.org"}; }

Header bearer(std::string token = "cmsl_pat_test") {
  return Header{"Authorization", "Bearer " + std::move(token)};
}

Header csrf(std::string token = "csrf-test-token") {
  return Header{"X-CSRF-Token", std::move(token)};
}

GatewayConfig test_config(std::size_t max_source = 1048576) {
  GatewayConfig config;
  config.public_origin = "https://cms.example.org";
  config.static_root = std::string(CMS_GATEWAY_WEB_ROOT) + "/public";
  config.default_locale = "en";
  config.max_source_bytes = max_source;
  config.max_form_bytes = 2 * 1024 * 1024;
  return config;
}

Response send(GatewayRouter& router, std::string method, std::string target,
              std::vector<Header> headers = {}, std::string body = {}) {
  Request request = cms::gateway::make_request(std::move(method), std::move(target),
                                               std::move(headers), std::move(body));
  return router.handle(request).sync_wait();
}

void expect_html_security(const Response& response, std::string_view label) {
  const std::string csp = header_of(response, "Content-Security-Policy");
  expect(contains(csp, "script-src 'self'"), std::string(label) + ": script-src self");
  expect(contains(csp, "style-src 'self'"), std::string(label) + ": style-src self");
  expect(!contains(csp, "unsafe-inline"), std::string(label) + ": no unsafe-inline");
  expect(!contains(csp, "unsafe-eval"), std::string(label) + ": no unsafe-eval");
  expect(header_of(response, "X-Content-Type-Options") == "nosniff",
         std::string(label) + ": nosniff");
  expect(header_of(response, "X-Frame-Options") == "DENY", std::string(label) + ": frame deny");
  expect(contains(header_of(response, "Strict-Transport-Security"), "max-age="),
         std::string(label) + ": hsts");
}

void test_html_types() {
  using cms::gateway::html::Html;
  using cms::gateway::html::TrustedHtml;
  static_assert(!std::is_constructible_v<TrustedHtml, std::string_view>);
  static_assert(!std::is_convertible_v<std::string_view, TrustedHtml>);
  static_assert(std::is_convertible_v<std::string_view, Html>);

  const std::string escaped = std::string(Html("<script>alert(\"x\")</script>&'").str());
  expect(escaped == "&lt;script&gt;alert(&quot;x&quot;)&lt;/script&gt;&amp;&#39;",
         "plain text escaped on construction");

  auto with_attrs = cms::gateway::html::element(
      "a", {cms::gateway::html::attr("href", "https://example.org/?a=1&b=2"),
            cms::gateway::html::attr("title", "\"quoted\" <tag>")},
      {Html("link")});
  expect(contains(with_attrs.str(), "href=\"https://example.org/?a=1&amp;b=2\""),
         "attribute value escaped");
  expect(contains(with_attrs.str(), "title=\"&quot;quoted&quot; &lt;tag&gt;\""),
         "quoted attribute escaped");

  bool threw = false;
  try {
    static_cast<void>(cms::gateway::html::element(
        "div", {cms::gateway::html::attr("style", "color:red")}, {}));
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  expect(threw, "inline style attribute refused");

  threw = false;
  try {
    static_cast<void>(cms::gateway::html::element(
        "div", {cms::gateway::html::attr("onclick", "alert(1)")}, {}));
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  expect(threw, "event handler attribute refused");

  const std::vector<std::string> unsafe_urls = {
      "javascript:alert(1)",
      "javascript&#58;alert(1)",
      "javascript&#58alert(1)",
      "java&#10script&#58alert(1)",
      "javascript&#0000000000000000000058;alert(1)",
      "javascript&colon;alert(1)",
      "&#106;avascript&#58;alert(1)",
      "&#x6a;avascript&#58;alert(1)",
      "java&#115;cript:alert(1)",
      "JAVASCRIPT:alert(1)",
      " javascript:alert(1)",
      "\tjavascript:alert(1)",
      "java\tscript:alert(1)",
      "java\nscript:alert(1)",
      "vbscript:msgbox(1)",
      "data:text/html,hi",
      "file:///etc/passwd",
      "//evil.example/path",
      "\\\\evil.example\\share",
      "java\\script:alert(1)",
  };
  for (const std::string& url : unsafe_urls) {
    threw = false;
    try {
      static_cast<void>(cms::gateway::html::element(
          "a", {cms::gateway::html::attr("href", url)}, {}));
    } catch (const std::invalid_argument&) {
      threw = true;
    }
    expect(threw, "unsafe URL refused: " + url);
  }
  for (const char* url : {"https://example.org/a?b=1&c=2", "http://example.org/x",
                          "mailto:learner@example.org", "/tasks/two-sum", "#main",
                          "?q=1", "tasks/relative"}) {
    threw = false;
    try {
      static_cast<void>(cms::gateway::html::element(
          "a", {cms::gateway::html::attr("href", std::string(url))}, {}));
    } catch (const std::invalid_argument&) {
      threw = true;
    }
    expect(!threw, "safe URL accepted: " + std::string(url));
  }

  threw = false;
  try {
    static_cast<void>(cms::gateway::html::element("script", {}, {}));
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  expect(threw, "script element refused");
  for (const char* source : {"//evil.example/x.js", "/static/../x.js", "/static/a\\b.js",
                             "/static/a b.js", "/static/a\n.js", "/static/a\"b.js"}) {
    threw = false;
    try {
      static_cast<void>(cms::gateway::html::script_ref(std::string_view(source)));
    } catch (const std::invalid_argument&) {
      threw = true;
    }
    expect(threw, "unsafe script_ref refused: " + std::string(source));
  }
  expect(contains(cms::gateway::html::script_ref("/static/island.js").str(),
                  "<script src=\"/static/island.js\" defer></script>"),
         "safe script_ref renders");

  const auto ok_statement = TrustedHtml::from_sanitized(
      cms::gateway::html::SanitizedSource::statement_html,
      "<p>Find <strong>two</strong> indices.</p><math display=\"inline\"><mi>x</mi></math>");
  expect(ok_statement.has_value(), "sanitized statement accepted");
  const auto ok_math = TrustedHtml::from_sanitized(
      cms::gateway::html::SanitizedSource::mathml,
      "<math display=\"block\"><mrow><mi>n</mi><mo>&#x2264;</mo><mn>3</mn></mrow></math>");
  expect(ok_math.has_value(), "sanitized mathml accepted");
  const auto ok_announcement = TrustedHtml::from_sanitized(
      cms::gateway::html::SanitizedSource::announcement_html,
      "<p>Read <a href=\"https://example.org/doc\" rel=\"noopener noreferrer\">the guide</a>.<br />"
      "</p><ul><li>item</li></ul>");
  expect(ok_announcement.has_value(), "sanitized announcement accepted");
  const auto ok_bank_markup = TrustedHtml::from_sanitized(
      cms::gateway::html::SanitizedSource::statement_html,
      "<section><p>Let <mstyle mathvariant=\"double-struck\">R</mstyle> be "
      "<mo stretchy=\"false\">+</mo><mspace width=\"0.5em\"/>"
      "<mtd rowspan=\"2\">x</mtd>.</p>"
      "<pre><code class=\"language-cpp\">int main() {}</code></pre></section>");
  expect(ok_bank_markup.has_value(), "bank sanitizer markup accepted");
  const auto golden_statement = TrustedHtml::from_sanitized(
      cms::gateway::html::SanitizedSource::statement_html,
      "<p>Write style= and javascript: literally in explanations; never use "
      "<code>style=value</code> attributes.</p><p>The word javascript: appears as data.</p>");
  expect(golden_statement.has_value(),
         "bank-sanitized statement text containing style= and javascript: accepted");

  const std::vector<std::string> unsafe = {
      "<p>ok</p><script>alert(1)</script>",
      "<style>body{color:red}</style>",
      "<iframe src=\"https://evil.example\"></iframe>",
      "<svg onload=\"alert(2)\"></svg>",
      "<form action=\"/x\"></form>",
      "<input type=\"text\" onclick=\"evil()\">",
      "<p style=\"color:red\">x</p>",
      "<a href=\"javascript:alert(3)\">bad</a>",
      "<a href=\"javascript&#58;alert(3)\">bad</a>",
      "<a href=\"javascript&#58alert(3)\">bad</a>",
      "<a href=\"java&#10script&#58alert(3)\">bad</a>",
      "<a href=\"javascript&#0000000000000000000058;alert(3)\">bad</a>",
      "<a href=\"data:text/html,hi\">bad</a>",
      "<a href=\"vbscript:msgbox(1)\">bad</a>",
      "<img src=x onerror=alert(1)>",
      "<p>unterminated",
      "<p>bad</p><p onclick=\"x\">y</p>",
      "<div/>",
      "<p/>",
      "<a href=\"/ok\"/>",
      "<span/>",
      "<div/onclick=alert(1)></div>",
      "<div /onclick=alert(1)></div>",
      "<a href=\"/x\"/onclick=alert(1)>x</a>",
      "<a href=/ok /onmouseover=alert(1)>x</a>",
  };
  for (const std::string& sample : unsafe) {
    expect(!TrustedHtml::from_sanitized(cms::gateway::html::SanitizedSource::statement_html,
                                        sample)
                .has_value(),
           "unsafe statement refused: " + sample);
  }
  expect(!TrustedHtml::from_sanitized(cms::gateway::html::SanitizedSource::mathml,
                                      "<p>html in mathml</p>")
              .has_value(),
         "html tag refused in mathml source");
  expect(!TrustedHtml::from_sanitized(cms::gateway::html::SanitizedSource::statement_html,
                                      std::string(300000, 'a'))
              .has_value(),
         "oversized fragment refused");
  const std::string with_nul = std::string("<p>a") + '\0' + "</p>";
  expect(!TrustedHtml::from_sanitized(cms::gateway::html::SanitizedSource::statement_html,
                                      with_nul)
              .has_value(),
         "null byte in fragment refused");

  Html trusted_use = *ok_statement;
  expect(contains(trusted_use.str(), "<p>Find <strong>two</strong> indices.</p>"),
         "trusted markup preserved without re-escaping");
  expect(!no_inline_style("<div STYLE = \"color:red\">x</div>") &&
             !no_event_handlers("<div OnClick=\"x\">x</div>"),
         "no-inline-style helper parses attribute names with case and whitespace");
}

void test_labels_and_url_helpers() {
  using cms::gateway::ui::difficulty_label;
  using cms::gateway::ui::language_label;
  using cms::gateway::ui::verdict_label;
  expect(verdict_label("ok") == "Accepted", "verdict ok label");
  expect(verdict_label("wrong_answer") == "Wrong answer", "verdict wrong_answer label");
  expect(verdict_label("wrong_format") == "Wrong output format", "verdict wrong_format label");
  expect(verdict_label("partially_correct") == "Partially correct",
         "verdict partially_correct label");
  expect(verdict_label("failed") == "Failed", "verdict failed label");
  expect(verdict_label("check_failed") == "Checker failed", "verdict check_failed label");
  expect(verdict_label("weird") == "Unknown result", "verdict unknown label");
  expect(language_label("cpp") == "C++" && language_label("python") == "Python" &&
             language_label("rust") == "Rust" && language_label("java") == "Java",
         "language labels");
  expect(language_label("c17") == "C" && language_label("cpp11") == "C++11" &&
             language_label("cpp14") == "C++14" && language_label("cpp17") == "C++17" &&
             language_label("cpp20") == "C++20" && language_label("cpp23") == "C++23" &&
             language_label("python3_cpython") == "Python" &&
             language_label("python3_pypy") == "PyPy" &&
             language_label("java_lts") == "Java",
         "exact language token labels");
  expect(difficulty_label("easy") == "Easy" && difficulty_label("weird") == "Unrated",
         "difficulty labels");
  expect(cms::gateway::safe_local_path_value("/foo\r\nX-Test:1") == "/tasks",
         "safe_local_path rejects CRLF");
  expect(cms::gateway::safe_local_path_value("\t//evil.example") == "/tasks",
         "safe_local_path rejects tab protocol-relative");
  expect(cms::gateway::safe_local_path_value("//evil.example") == "/tasks",
         "safe_local_path rejects protocol-relative");
  expect(cms::gateway::safe_local_path_value("/tasks?lang=th") == "/tasks?lang=th",
         "safe_local_path keeps local query");
  expect(cms::gateway::url_encode("a b/c") == "a%20b%2Fc", "url_encode encodes unreserved set");
  expect(!cms::gateway::is_safe_header_value("a\r\nb"), "header value rejects CRLF");
  expect(!cms::gateway::is_safe_path_segment("a/b"), "path segment rejects slash");
}

void test_mathml_components() {
  using cms::gateway::ui::Html;
  auto numerator = cms::gateway::ui::math_mrow(
      {cms::gateway::ui::math_mi("a"), cms::gateway::ui::math_mo("+"),
       cms::gateway::ui::math_mn("1")});
  auto denominator = cms::gateway::ui::math_mrow({cms::gateway::ui::math_mi("b")});
  auto fraction = cms::gateway::ui::math_mfrac(numerator, denominator);
  auto root = cms::gateway::ui::math_msqrt(cms::gateway::ui::math_mi("n"));
  auto math = cms::gateway::ui::math_element(
      "inline", cms::gateway::ui::math_mrow({fraction, root}));
  expect(contains(math.str(), "<math display=\"inline\">"), "native math element emitted");
  expect(contains(math.str(), "<mfrac>"), "mfrac emitted");
  expect(contains(math.str(), "<msqrt>"), "msqrt emitted");
  expect(!contains(math.str(), "style="), "mathml has no inline style");
  bool threw = false;
  try {
    static_cast<void>(cms::gateway::ui::math_element("weird", Html("x")));
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  expect(threw, "invalid math display mode refused");
}

void test_csp_headers() {
  auto joined = [](const std::vector<Header>& headers) {
    std::string out;
    for (const Header& header : headers) {
      out += header.name + ": " + header.value + "\n";
    }
    return out;
  };
  const std::string html = joined(cms::gateway::html_security_headers());
  expect(contains(html, "Content-Security-Policy: default-src 'self'; script-src 'self'; "
                        "style-src 'self'"),
         "strict CSP present");
  expect(!contains(html, "unsafe-inline"), "strict CSP has no unsafe-inline");
  expect(contains(html, "Strict-Transport-Security"), "HSTS present");
  expect(contains(html, "X-Content-Type-Options: nosniff"), "nosniff present");
  expect(contains(html, "Referrer-Policy: no-referrer"), "referrer policy present");
  expect(contains(html, "X-Frame-Options: DENY"), "frame options deny");
  const std::string static_headers = joined(cms::gateway::static_security_headers());
  expect(contains(static_headers, "Strict-Transport-Security") &&
             contains(static_headers, "X-Content-Type-Options: nosniff") &&
             contains(static_headers, "Cache-Control: public, max-age=300"),
         "static security headers");
  const std::string sse = joined(cms::gateway::sse_headers());
  expect(contains(sse, "Cache-Control: no-cache, no-transform") &&
             contains(sse, "X-Accel-Buffering: no"),
         "sse headers");
}

void test_json() {
  using cms::gateway::JsonWriter;
  expect(cms::gateway::json_quote("a\"b\\c\n\t") == "\"a\\\"b\\\\c\\n\\t\"", "json quote escapes");
  expect(cms::gateway::json_quote("ก") == "\"ก\"", "json quote preserves utf8");
  expect(cms::gateway::json_quote(std::string("\x01", 1)) == "\"\\u0001\"",
         "json quote escapes control bytes");
  JsonWriter writer;
  writer.begin_object();
  writer.key("items").begin_array();
  writer.begin_object();
  writer.key("id").number(7);
  writer.key("ok").boolean(true);
  writer.key("name").string("a\"b");
  writer.end_object();
  writer.end_array();
  writer.key("empty").null_value();
  writer.end_object();
  expect(writer.str() == "{\"items\":[{\"id\":7,\"ok\":true,\"name\":\"a\\\"b\"}],\"empty\":null}",
         "json writer nested structure");
  std::vector<std::pair<std::string, std::string>> fields;
  expect(cms::gateway::parse_flat_json_strings(
             "{\"task_slug\":\"two-sum\",\"source\":\"int main() {}\\n\"}", fields),
         "flat json parser accepts object");
  expect(fields.size() == 2 && fields[1].second == "int main() {}\n", "flat json parser fields");
  std::vector<std::pair<std::string, std::string>> invalid;
  expect(!cms::gateway::parse_flat_json_strings("{\"a\":1}", invalid),
         "flat json parser rejects non-string value");
  cms::gateway::SubmissionAccepted accepted{"sub-1", "run-1", "cms.judge.events.submission.run-1"};
  const std::string accepted_json = cms::gateway::api::submission_accepted_json(accepted);
  expect(contains(accepted_json, "\"stream_url\":\"/api/v1/submissions/sub-1/stream\""),
         "accepted json exposes stream url");
  expect(!contains(accepted_json, "stream_topic") &&
             !contains(accepted_json, "cms.judge.events"),
         "accepted json hides internal stream topic");
  const cms::gateway::SubmissionAccepted encoded_id{"sub/1?x#y", "run-1", "topic"};
  const std::string encoded_json = cms::gateway::api::submission_accepted_json(encoded_id);
  expect(contains(encoded_json, "\"stream_url\":\"/api/v1/submissions/sub%2F1%3Fx%23y/stream\""),
         "API stream_url percent-encodes the submission id");
  cms::gateway::SubmissionStatus encoded_status;
  encoded_status.submission_id = "sub/1?x#y";
  encoded_status.state = "queued";
  encoded_status.verdict = "pending";
  expect(contains(cms::gateway::api::submission_status_json(encoded_status),
                  "sub%2F1%3Fx%23y/stream"),
         "API status stream_url percent-encodes the submission id");
}

class RecordingSink : public cms::gateway::SseSink {
 public:
  bool send(std::string_view frame) override {
    if (!open || fail_send) {
      return false;
    }
    frames.emplace_back(frame);
    return true;
  }
  void close() override {
    ++closes;
    open = false;
  }
  std::vector<std::string> frames;
  int closes{0};
  bool open{true};
  bool fail_send{false};
};

void test_sse() {
  using cms::gateway::JudgeStreamHub;
  using cms::gateway::SseEvent;
  const SseEvent event{"test", cms::gateway::api::judge_test_event_json(
                                   cms::gateway::TestCaseResult{1, "ok", 12, 1024, ""},
                                   "running"),
                       "7"};
  const std::string frame = cms::gateway::encode_sse(event);
  expect(contains(frame, "event: test\n") && contains(frame, "id: 7\n") &&
             contains(frame, "data: {\"run_state\":\"running\"") &&
             frame.ends_with("\n\n"),
         "sse frame lines");
  const std::string cr = cms::gateway::encode_sse(SseEvent{"update", "x\revent:run", ""});
  expect(contains(cr, "data: x\ndata: event:run\n\n") &&
             cr.find("\nevent: run") == std::string::npos,
         "sse bare CR cannot inject an event line");
  const std::string crlf = cms::gateway::encode_sse(SseEvent{"update", "a\r\nb", ""});
  expect(contains(crlf, "data: a\ndata: b\n\n"), "sse CRLF normalized");
  bool threw = false;
  try {
    static_cast<void>(cms::gateway::encode_sse(SseEvent{"bad event", "x", ""}));
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  expect(threw, "invalid sse event name refused");

  JudgeStreamHub hub(2, 4, 1000, 100, 1048576);
  auto first = std::make_shared<RecordingSink>();
  auto second = std::make_shared<RecordingSink>();
  auto third = std::make_shared<RecordingSink>();
  auto fourth = std::make_shared<RecordingSink>();
  auto s1 = hub.subscribe("session-a", "topic-1", first, 100);
  auto s2 = hub.subscribe("session-a", "topic-1", second, 100);
  expect(s1.has_value() && s2.has_value(), "sse subscribe under cap");
  expect(!hub.subscribe("session-a", "topic-1", third, 100).has_value(),
         "sse per-session cap refuses extra stream");
  auto shared = hub.subscribe("session-b", "topic-1", third, 100);
  expect(shared.has_value(), "sse second session watches the same topic");
  expect(hub.check_subscription("session-b", "topic-1", 100).has_value(),
         "sse precheck allows shared topic viewers");
  auto s3 = hub.subscribe("session-c", "topic-2", fourth, 100);
  expect(s3.has_value(), "sse third session different topic accepted");
  auto fifth = std::make_shared<RecordingSink>();
  expect(!hub.subscribe("session-d", "topic-3", fifth, 100).has_value(),
         "sse global cap refuses extra stream");
  expect(hub.active_streams() == 4 && hub.session_streams("session-a") == 2 &&
             hub.topic_streams("topic-1") == 3,
         "sse active and session counts");
  hub.publish("topic-1", SseEvent{"test", "{\"x\":1}", ""});
  expect(first->frames.size() == 1 && second->frames.size() == 1 &&
             third->frames.size() == 1 && fourth->frames.empty(),
         "sse publish reaches every viewer of the topic");
  hub.tick(250);
  expect(contains(first->frames.back(), ": keep-alive\n\n"), "sse heartbeat comment emitted");
  hub.tick(2000);
  expect(first->closes == 1 && second->closes == 1 && third->closes == 1 &&
             fourth->closes == 1,
         "sse tick closes expired streams");
  expect(hub.active_streams() == 0, "sse expired streams removed");

  auto owner_after = hub.subscribe("session-b", "topic-1", std::make_shared<RecordingSink>(), 3000);
  expect(owner_after.has_value(), "sse topic accepts viewers after streams close");

  JudgeStreamHub cursor_hub(4, 8, 100000, 100000, 1048576);
  auto viewer_a = std::make_shared<RecordingSink>();
  auto viewer_b = std::make_shared<RecordingSink>();
  auto stream_a = cursor_hub.subscribe("viewer-a", "shared-topic", viewer_a, 0, 0);
  auto stream_b = cursor_hub.subscribe("viewer-b", "shared-topic", viewer_b, 0, 2);
  expect(stream_a.has_value() && stream_b.has_value(),
         "sse independent per-viewer cursors subscribe");
  cursor_hub.publish("shared-topic", SseEvent{"test", "{}", "run-1:1", 1});
  cursor_hub.publish("shared-topic", SseEvent{"test", "{}", "run-1:2", 2});
  cursor_hub.publish("shared-topic", SseEvent{"test", "{}", "run-1:3", 3});
  expect(viewer_a->frames.size() == 3 && viewer_b->frames.size() == 1 &&
             contains(viewer_b->frames.front(), "id: run-1:3"),
         "sse viewer cursor filters already-delivered sequence numbers");
  cursor_hub.publish("shared-topic", SseEvent{"test", "{}", "run-1:3", 3});
  expect(viewer_a->frames.size() == 3 && viewer_b->frames.size() == 1,
         "sse duplicate sequence is not delivered twice");

  JudgeStreamHub snapshot_hub(2, 4, 100000, 100000, 1048576);
  auto snapshot_sink = std::make_shared<RecordingSink>();
  auto snapshot_reservation = snapshot_hub.reserve("viewer-s", "snapshot-topic", 0, 1);
  expect(snapshot_reservation.has_value(), "sse snapshot reservation");
  snapshot_hub.publish("snapshot-topic", SseEvent{"test", "{\"x\":2}", "run-1:2", 2});
  snapshot_hub.publish("snapshot-topic", SseEvent{"test", "{\"x\":1}", "run-1:1", 1});
  auto snapshot_attach = snapshot_hub.attach(*snapshot_reservation, snapshot_sink, 0,
                                             "event: snapshot\ndata: {}\n\n");
  expect(snapshot_attach.has_value() && snapshot_sink->frames.size() == 2 &&
             contains(snapshot_sink->frames[0], "event: snapshot") &&
             contains(snapshot_sink->frames[1], "id: run-1:2"),
         "sse snapshot frame precedes buffered live events");

  JudgeStreamHub fail_hub(1, 1, 100000, 100, 1048576);
  auto failing = std::make_shared<RecordingSink>();
  failing->fail_send = true;
  auto stream_id = fail_hub.subscribe("s", "t", failing, 0);
  expect(stream_id.has_value(), "sse failing sink subscribe");
  fail_hub.publish("t", SseEvent{"test", "{}", ""});
  expect(fail_hub.active_streams() == 0 && failing->closes >= 1,
         "sse failed send unsubscribes and closes");

  JudgeStreamHub beat_fail(1, 1, 100000, 100, 1048576);
  auto beat_sink = std::make_shared<RecordingSink>();
  expect(beat_fail.subscribe("s", "t", beat_sink, 0).has_value(), "sse beat sink subscribe");
  beat_sink->fail_send = true;
  beat_fail.tick(150);
  expect(beat_fail.active_streams() == 0 && beat_sink->closes >= 1,
         "sse failed heartbeat unsubscribes");

  JudgeStreamHub byte_hub(1, 1, 100000, 100000, 8);
  auto byte_sink = std::make_shared<RecordingSink>();
  expect(byte_hub.subscribe("s", "t", byte_sink, 0).has_value(), "sse byte cap subscribe");
  byte_hub.publish("t", SseEvent{"test", "{\"long\":\"payload\"}", ""});
  expect(byte_hub.active_streams() == 0 && byte_sink->frames.empty(),
         "sse byte cap closes without sending");

  JudgeStreamHub event_cap_hub(1, 1, 100000, 100000, 1048576);
  auto sink = std::make_shared<RecordingSink>();
  expect(event_cap_hub.subscribe("s", "t", sink, 0).has_value(), "sse cap hub subscribe");
  for (std::size_t index = 0; index < cms::gateway::MAX_EVENTS_PER_STREAM; ++index) {
    event_cap_hub.publish("t", SseEvent{"test", "{}", ""});
  }
  expect(event_cap_hub.active_streams() == 0, "sse event cap closes stream");
  expect(sink->frames.size() == cms::gateway::MAX_EVENTS_PER_STREAM,
         "sse event cap reserves and sends bounded events");
  expect(sink->closes >= 1, "sse event cap closes sink");

  JudgeStreamHub concurrent_hub(16, 64, 100000, 100000, 1048576);
  auto shared_sink = std::make_shared<RecordingSink>();
  expect(concurrent_hub.subscribe("sess", "topic", shared_sink, 0).has_value(),
         "sse concurrent subscribe");
  std::atomic<bool> stop{false};
  std::size_t publish_counter = 0;
  std::thread publisher([&]() {
    while (!stop.load()) {
      concurrent_hub.publish("topic", SseEvent{"test", "{\"x\":1}", ""});
      std::this_thread::yield();
      if ((++publish_counter % 64) == 0) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
    }
  });
  std::thread subscriber([&]() {
    for (int index = 0; index < 50; ++index) {
      auto extra = concurrent_hub.subscribe("sess" + std::to_string(index), "topic",
                                            std::make_shared<RecordingSink>(), 0);
      if (extra.has_value()) {
        concurrent_hub.unsubscribe(*extra);
      }
    }
  });
  subscriber.join();
  stop.store(true);
  publisher.join();
  expect(concurrent_hub.session_streams("sess") == 1, "sse concurrent publish/unsubscribe stable");

  JudgeStreamHub reservation_hub(4, 100, 100000, 100000, 1048576);
  auto reserved = reservation_hub.reserve("session-r", "topic-r", 0);
  expect(reserved.has_value() &&
             reservation_hub.session_streams("session-r") == 1,
         "sse reserve consumes a session slot atomically");
  auto reserved_sink = std::make_shared<RecordingSink>();
  auto attached = reservation_hub.attach(*reserved, reserved_sink, 0);
  expect(attached.has_value() && *attached == *reserved,
         "sse attach consumes the reservation");
  reservation_hub.publish("topic-r", SseEvent{"test", "{\"x\":2}", ""});
  expect(reserved_sink->frames.size() == 1, "sse reserved stream receives events");
  reservation_hub.unsubscribe(*attached);
  expect(reservation_hub.active_streams() == 0, "sse unsubscribe releases reservation slot");
  auto pending = reservation_hub.reserve("session-p", "topic-p", 0);
  expect(pending.has_value(), "sse pending reserve");
  reservation_hub.release(*pending);
  expect(reservation_hub.active_streams() == 0, "sse release frees an unattached reservation");

  JudgeStreamHub buffer_hub(4, 100, 100000, 100000, 1048576);
  auto buffered = buffer_hub.reserve("session-b", "topic-b", 0);
  expect(buffered.has_value(), "sse buffer reserve");
  buffer_hub.publish("topic-b", SseEvent{"test", "{\"seq\":1}", "1"});
  buffer_hub.publish("topic-b", SseEvent{"test", "{\"seq\":2}", "2"});
  auto buffered_sink = std::make_shared<RecordingSink>();
  auto buffered_attached = buffer_hub.attach(*buffered, buffered_sink, 0);
  expect(buffered_attached.has_value() && buffered_sink->frames.size() == 2 &&
             contains(buffered_sink->frames[0], "id: 1\n") &&
             contains(buffered_sink->frames[1], "id: 2\n"),
         "reserved stream buffers events until attach flushes them");
  buffer_hub.publish("topic-b", SseEvent{"test", "{\"seq\":3}", "3"});
  expect(buffered_sink->frames.size() == 3, "attached stream receives live events after flush");

  JudgeStreamHub overflow_hub(4, 100, 100000, 100000, 8);
  auto overflow_reserved = overflow_hub.reserve("session-o", "topic-o", 0);
  expect(overflow_reserved.has_value(), "sse overflow reserve");
  overflow_hub.publish("topic-o", SseEvent{"test", "{\"long\":true}", ""});
  auto overflow_sink = std::make_shared<RecordingSink>();
  auto overflow_attached = overflow_hub.attach(*overflow_reserved, overflow_sink, 0);
  expect(!overflow_attached.has_value() && overflow_hub.active_streams() == 0,
         "reserved stream overflow refuses attach");

  auto shutdown_sink = std::make_shared<RecordingSink>();
  auto shutdown_stream = buffer_hub.subscribe("session-s", "topic-s", shutdown_sink, 0);
  auto shutdown_reserved = buffer_hub.reserve("session-q", "topic-q", 0);
  expect(shutdown_stream.has_value() && shutdown_reserved.has_value(), "sse shutdown fixtures");
  buffer_hub.shutdown();
  expect(buffer_hub.active_streams() == 0 && shutdown_sink->closes >= 1,
         "hub shutdown closes active streams and clears reservations");

  JudgeStreamHub cap_race_hub(4, 100, 100000, 100000, 1048576);
  std::vector<std::optional<std::uint64_t>> reservations(16);
  std::vector<std::thread> racers;
  for (std::size_t index = 0; index < reservations.size(); ++index) {
    racers.emplace_back([&, index]() {
      auto result = cap_race_hub.reserve("race-session", "race-topic", 0);
      if (result.has_value()) {
        reservations[index] = *result;
      }
    });
  }
  for (std::thread& racer : racers) {
    racer.join();
  }
  std::size_t reserved_count = 0;
  for (const auto& entry : reservations) {
    if (entry.has_value()) {
      ++reserved_count;
      cap_race_hub.release(*entry);
    }
  }
  expect(reserved_count == 4, "sse concurrent pre-stream reservations stop at the session cap");
}

void test_auth_routes() {
  auto backend = std::make_unique<FakeBackend>();
  auto router = std::make_unique<GatewayRouter>(backend->services(), test_config());

  auto health = send(*router, "GET", "/healthz");
  expect(health.status == 200 && health.body == "ok\n" &&
             contains(header_of(health, "Content-Type"), "text/plain"),
         "healthz answers plain ok without authentication");
  auto health_method = send(*router, "POST", "/healthz");
  expect(health_method.status == 405 && header_of(health_method, "Allow") == "GET, HEAD",
         "healthz rejects non-GET with Allow");

  auto redirect = send(*router, "GET", "/tasks");
  expect(redirect.status == 303 &&
             header_of(redirect, "Location") == "/auth/sign-in?next=%2Ftasks",
         "unauthenticated /tasks redirects with next");
  auto sign_in = send(*router, "GET", "/auth/sign-in");
  expect(sign_in.status == 200, "sign-in page renders");
  expect_html_security(sign_in, "sign-in");
  expect(contains(sign_in.body, "<html lang=\"en\""), "chrome language is English");
  expect(contains(sign_in.body, "Sign in with password") &&
             contains(sign_in.body, "href=\"/auth/passkey") &&
             contains(sign_in.body, "href=\"/auth/oidc"),
         "sign-in methods present");
  expect(only_external_scripts(sign_in.body) && no_inline_style(sign_in.body),
         "sign-in has external scripts and no inline style");
  const auto method_bad = send(*router, "POST", "/auth/sign-in", {origin()}, "");
  expect(method_bad.status == 405 && header_of(method_bad, "Allow") == "GET",
         "405 names real allowed method");

  auto no_origin = send(*router, "POST", "/auth/password", {},
                        "email=learner@example.org&password=learner-pass");
  expect(no_origin.status == 403, "password sign-in without origin refused");
  auto bad = send(*router, "POST", "/auth/password", {origin()},
                  "email=learner@example.org&password=wrong&next=%2Fclassrooms");
  expect(bad.status == 401 && contains(bad.body, "Sign-in failed") &&
             contains(bad.body, "value=\"learner@example.org\"") &&
             contains(bad.body, "value=\"/classrooms\""),
         "failed sign-in re-renders with email and next preserved");
  auto good = send(*router, "POST", "/auth/password", {origin()},
                   "email=learner@example.org&password=learner-pass&next=%2Fadmin");
  expect(good.status == 303 && header_of(good, "Location") == "/admin",
         "password sign-in redirects to local next");
  expect(header_contains(good, "Set-Cookie", "__Host-cms_session=test-session"),
         "password sign-in sets host cookie");
  expect(header_contains(good, "Set-Cookie", "HttpOnly") &&
             header_contains(good, "Set-Cookie", "Secure") &&
             header_contains(good, "Set-Cookie", "SameSite=Lax"),
         "cookie flags");
  expect(header_contains(good, "Set-Cookie", "__Host-cms_csrf=csrf-test-token"),
         "password sign-in persists csrf token in its own host cookie");
  auto injected = send(*router, "POST", "/auth/password", {origin()},
                       "email=learner@example.org&password=learner-pass&next=%2Ffoo%0D%0AX-Test%3A1");
  expect(injected.status == 303 && header_of(injected, "Location") == "/tasks",
         "CRLF in next falls back to /tasks");
  expect(!header_contains(injected, "X-Test", "1"), "CRLF next injects no header");
  auto tab_next = send(*router, "POST", "/auth/password", {origin()},
                       "email=learner@example.org&password=learner-pass&next=%09%2F%2Fevil.example");
  expect(tab_next.status == 303 && header_of(tab_next, "Location") == "/tasks",
         "tab protocol-relative next rejected");

  auto totp_step = send(*router, "POST", "/auth/password", {origin()},
                        "email=totp@example.org&password=totp-pass&next=%2Fclassrooms");
  expect(totp_step.status == 303 && header_of(totp_step, "Location") == "/auth/totp?next=%2Fclassrooms",
         "totp redirect keeps challenge out of URL");
  expect(!contains(header_of(totp_step, "Location"), "challenge"),
         "totp challenge is not in the redirect URL");
  expect(header_contains(totp_step, "Set-Cookie", "__Host-cms_totp=challenge-1"),
         "totp challenge set in short-lived cookie");
  expect(header_contains(totp_step, "Set-Cookie", "HttpOnly") &&
             header_contains(totp_step, "Set-Cookie", "Secure") &&
             header_contains(totp_step, "Set-Cookie", "SameSite=Lax") &&
             header_contains(totp_step, "Set-Cookie", "Max-Age=600") &&
             header_contains(totp_step, "Set-Cookie", "Path=/"),
         "totp cookie carries secure attributes");
  auto totp_step_thai = send(*router, "POST", "/auth/password?lang=th", {origin()},
                             "email=totp@example.org&password=totp-pass&next=%2Fclassrooms");
  expect(header_of(totp_step_thai, "Location") ==
             "/auth/totp?next=%2Fclassrooms&lang=th",
         "totp redirect preserves locale and next");
  auto totp_page_missing = send(*router, "GET", "/auth/totp");
  expect(totp_page_missing.status == 400, "totp without challenge cookie is 400");
  auto totp_page = send(*router, "GET", "/auth/totp?next=%2Fclassrooms",
                        {Header{"Cookie", "__Host-cms_totp=challenge-1"}});
  expect(totp_page.status == 200 && contains(totp_page.body, "name=\"code\"") &&
             contains(totp_page.body, "inputmode=\"numeric\"") &&
             contains(totp_page.body, "pattern=\"[0-9]*\"") &&
             contains(totp_page.body, "maxlength=\"6\"") &&
             !contains(totp_page.body, "name=\"challenge_id\""),
         "totp page renders constrained input without hidden challenge");
  auto totp_form_only = send(*router, "POST", "/auth/totp", {origin()},
                             "challenge_id=challenge-1&code=123456&next=%2Fclassrooms");
  expect(totp_form_only.status == 400, "totp form challenge_id is not accepted without cookie");
  auto totp_bad = send(*router, "POST", "/auth/totp",
                       {origin(), Header{"Cookie", "__Host-cms_totp=challenge-1"}},
                       "code=000000&next=%2Fclassrooms");
  expect(totp_bad.status == 401 && contains(totp_bad.body, "aria-invalid=\"true\"") &&
             contains(totp_bad.body, "id=\"code-error\"") &&
             contains(totp_bad.body, "aria-describedby=\"code-error\""),
         "wrong totp is 401 with field error association");
  auto totp_good = send(*router, "POST", "/auth/totp",
                        {origin(), Header{"Cookie", "__Host-cms_totp=challenge-1"}},
                        "challenge_id=evil&code=123456&next=%2Fclassrooms");
  expect(totp_good.status == 303 && header_of(totp_good, "Location") == "/classrooms" &&
             header_contains(totp_good, "Set-Cookie", "__Host-cms_session=test-session"),
         "totp success uses cookie challenge and honors next");
  expect(header_contains(totp_good, "Set-Cookie", "Max-Age=0"),
         "totp success clears challenge cookie");

  auto passkey_page = send(*router, "GET", "/auth/passkey?next=%2Fclassrooms");
  expect(passkey_page.status == 200 && contains(passkey_page.body, "data-passkey=\"true\"") &&
             contains(passkey_page.body, "src=\"/static/auth.js\"") &&
             contains(passkey_page.body, "data-next=\"/classrooms\""),
         "passkey page renders next and script");
  auto options = send(*router, "POST", "/auth/passkey/options", {origin()},
                      "{\"email\":\"learner@example.org\"}");
  expect(options.status == 200 && contains(options.body, "\"options\":{\"challenge\":"),
         "passkey options JSON");
  expect(header_contains(options, "Set-Cookie", "__Host-cms_passkey=passkey-challenge-1") &&
             header_contains(options, "Set-Cookie", "HttpOnly"),
         "passkey options binds challenge id in cookie");
  auto passkey_bad = send(*router, "POST", "/auth/passkey", {origin()},
                          "{\"credential\":\"nope\"}");
  expect(passkey_bad.status == 401, "bad passkey response is 401");
  auto passkey_good = send(*router, "POST", "/auth/passkey?next=%2Fclassrooms", {origin()},
                           "{\"credential\":\"passkey-ok\"}");
  expect(passkey_good.status == 303 && header_of(passkey_good, "Location") == "/classrooms",
         "passkey success honors next");
  expect(header_contains(passkey_good, "Set-Cookie", "__Host-cms_passkey=;") &&
             header_contains(passkey_good, "Set-Cookie", "Max-Age=0"),
         "passkey success clears challenge cookie");

  auto oidc_page = send(*router, "GET", "/auth/oidc");
  expect(oidc_page.status == 200 && contains(oidc_page.body, "/auth/oidc/start?provider=school"),
         "oidc page renders provider link");
  auto oidc_start = send(*router, "GET", "/auth/oidc/start?provider=school");
  expect(oidc_start.status == 303 &&
             contains(header_of(oidc_start, "Location"), "https://idp.example.org/"),
         "oidc start redirects");
  auto oidc_bad_provider = send(*router, "GET", "/auth/oidc/start?provider=evil");
  expect(oidc_bad_provider.status == 400 &&
             contains(oidc_bad_provider.body, "The request contains invalid input."),
         "unknown oidc provider refused with public message");
  auto oidc_callback = send(*router, "GET", "/auth/oidc/callback?code=oidc-ok&state=school");
  expect(oidc_callback.status == 303 &&
             header_contains(oidc_callback, "Set-Cookie", "__Host-cms_session="),
         "oidc callback sets cookie");

  auto step_up_unauth = send(*router, "GET", "/auth/step-up");
  expect(step_up_unauth.status == 303 &&
             header_of(step_up_unauth, "Location") == "/auth/sign-in?next=%2Fauth%2Fstep-up",
         "step-up requires sign-in");
  auto step_up_unauth_thai = send(*router, "GET", "/auth/step-up?lang=th");
  expect(step_up_unauth_thai.status == 303 &&
             header_of(step_up_unauth_thai, "Location") ==
                 "/auth/sign-in?next=%2Fauth%2Fstep-up%3Flang%3Dth&lang=th",
         "unauth step-up redirect keeps locale");
  auto auth_root_thai = send(*router, "GET", "/auth?lang=th");
  expect(auth_root_thai.status == 303 &&
             header_of(auth_root_thai, "Location") == "/auth/sign-in?lang=th",
         "/auth redirect keeps locale");
  backend->sign_in();
  auto step_up_page = send(*router, "GET", "/auth/step-up", {cookie()});
  expect(step_up_page.status == 200 && contains(step_up_page.body, "inputmode=\"numeric\"") &&
             contains(step_up_page.body, "pattern=\"[0-9]*\"") &&
             contains(step_up_page.body, "maxlength=\"6\""),
         "step-up page renders for signed-in actor");
  auto step_up_missing_csrf =
      send(*router, "POST", "/auth/step-up", {cookie(), origin()}, "code=123456");
  expect(step_up_missing_csrf.status == 403, "step-up requires CSRF token");
  auto step_up_bad = send(*router, "POST", "/auth/step-up", {cookie(), origin(), csrf()},
                          "code=000000&next=%2Fadmin");
  expect(step_up_bad.status == 403 && contains(step_up_bad.body, "code was not accepted"),
         "bad step-up code shows feedback");
  expect(contains(step_up_bad.body, "aria-invalid=\"true\"") &&
             contains(step_up_bad.body, "aria-describedby=\"code-error\"") &&
             contains(step_up_bad.body, "id=\"code-error\""),
         "step-up error associates field with message");
  auto step_up = send(*router, "POST", "/auth/step-up", {cookie(), origin(), csrf()},
                      "code=123456&next=%2Fadmin");
  expect(step_up.status == 303 && header_of(step_up, "Location") == "/admin",
         "step-up redirects after valid code");
  backend->set_empty_step_up_token(true);
  auto empty_token = send(*router, "POST", "/auth/step-up", {cookie(), origin(), csrf()},
                          "code=123456&next=%2Fadmin");
  expect(empty_token.status == 500 && contains(empty_token.body, "Session error") &&
             contains(empty_token.body, "could not be refreshed"),
         "empty step-up token returns an error page instead of throwing");
  backend->set_empty_step_up_token(false);

  auto sign_out_cross = send(*router, "POST", "/auth/sign-out",
                             {cookie(), origin(), csrf(), Header{"Sec-Fetch-Site", "cross-site"}});
  expect(sign_out_cross.status == 403, "cross-site sign-out refused");
  auto sign_out = send(*router, "POST", "/auth/sign-out", {cookie(), origin(), csrf()});
  expect(sign_out.status == 303 && header_of(sign_out, "Location") == "/auth/sign-in" &&
             header_contains(sign_out, "Set-Cookie", "Max-Age=0") &&
             header_contains(sign_out, "Set-Cookie", "__Host-cms_session=;") &&
             header_contains(sign_out, "Set-Cookie", "__Host-cms_csrf=;"),
         "sign-out clears session and csrf cookies");

  backend->sign_in();
  backend->set_session_rotation("test-session", "rotated-session");
  auto rotated = send(*router, "GET", "/tasks", {cookie()});
  expect(rotated.status == 200 &&
             header_contains(rotated, "Set-Cookie", "__Host-cms_session=rotated-session") &&
             header_contains(rotated, "Set-Cookie", "__Host-cms_csrf=csrf-test-token"),
         "rotated session token emitted as Set-Cookie and refreshes csrf cookie");
  auto after_rotation = send(*router, "GET", "/tasks", {cookie("rotated-session")});
  expect(after_rotation.status == 200, "rotated session token accepted");
}

void test_task_and_submission_routes() {
  auto backend = std::make_unique<FakeBackend>();
  backend->sign_in();
  auto router = std::make_unique<GatewayRouter>(backend->services(), test_config());

  auto root = send(*router, "GET", "/", {cookie()});
  expect(root.status == 303 && header_of(root, "Location") == "/tasks", "root redirects to tasks");

  auto bank = send(*router, "GET", "/tasks", {cookie()});
  expect(bank.status == 200, "task bank renders");
  expect_html_security(bank, "task bank");
  expect(contains(bank.body, "<html lang=\"en\""), "html lang attribute");
  expect(contains(bank.body, "href=\"#main\"") && contains(bank.body, "id=\"main\"") &&
             count_of(bank.body, "<h1") == 1,
         "skip link, main landmark and single h1");
  expect(contains(bank.body, "href=\"/classrooms\"") &&
             contains(bank.body, "aria-current=\"page\""),
         "nav includes classrooms and active state");
  expect(!contains(bank.body, "href=\"/admin\""), "learner nav hides admin link");
  expect(!contains(bank.body, "<h3"), "task bank has no h1-to-h3 heading skip");
  expect(contains(bank.body, "Two Sum") && contains(bank.body, "Difficulty: Easy") &&
             contains(bank.body, "Rating 1200"),
         "task card labels difficulty and rating");
  expect(contains(bank.body, "for=\"q\""), "search input labelled");
  expect(only_external_scripts(bank.body) && no_inline_style(bank.body) &&
             no_event_handlers(bank.body),
         "task bank markup constraints");

  auto thai = send(*router, "GET", "/tasks?lang=th", {cookie(), Header{"Accept-Language", "en"}});
  expect(thai.status == 200 && contains(thai.body, "<html lang=\"th\"") &&
             contains(thai.body, "?lang=th") &&
             contains(thai.body, "name=\"lang\" value=\"th\"") &&
             contains(thai.body, "lang=\"en\">Two Sum</a>") &&
             contains(thai.body, "คลังโจทย์") &&
             header_of(thai, "Content-Language") == "th",
         "locale th renders Thai chrome, keeps content language and matches Content-Language");
  auto unauth_thai = send(*router, "GET", "/tasks?lang=th");
  expect(unauth_thai.status == 303 &&
             header_of(unauth_thai, "Location") ==
                 "/auth/sign-in?next=%2Ftasks%3Flang%3Dth",
         "sign-in redirect keeps locale in next");
  auto unauth_query =
      send(*router, "GET", "/tasks?q=two&track=arrays&lang=th");
  expect(unauth_query.status == 303 &&
             header_of(unauth_query, "Location") ==
                 "/auth/sign-in?next=%2Ftasks%3Fq%3Dtwo%26track%3Darrays%26lang%3Dth",
         "sign-in redirect keeps search, track and locale in next");
  auto switch_query =
      send(*router, "GET", "/tasks?q=two&lang=en", {cookie(), Header{"Accept-Language", "en"}});
  expect(contains(switch_query.body, "href=\"?q=two&amp;lang=th\""),
         "language switcher preserves current query");
  backend->set_actor_locale("th");
  auto actor_thai = send(*router, "GET", "/tasks", {cookie()});
  expect(actor_thai.status == 200 && header_of(actor_thai, "Content-Language") == "th" &&
             contains(actor_thai.body, "?lang=th"),
         "actor locale th drives Content-Language");
  backend->set_actor_locale("en");
  auto accept_thai = send(*router, "GET", "/tasks", {cookie(), Header{"Accept-Language", "th-TH,th;q=0.9"}});
  expect(accept_thai.status == 200 && header_of(accept_thai, "Content-Language") == "th",
         "Accept-Language selects content locale");
  auto filtered = send(*router, "GET", "/tasks?q=two", {cookie()});
  expect(filtered.status == 200 && contains(filtered.body, "Two Sum") &&
             !contains(filtered.body, "A Plus B"),
         "search filter narrows task list");
  auto empty = send(*router, "GET", "/tasks?q=zzzz&track=arrays", {cookie()});
  expect(empty.status == 200 && contains(empty.body, "No task matches") &&
             contains(empty.body, "zzzz") && contains(empty.body, "arrays"),
         "empty state cites search and track filter");
  backend->set_tasks_next_cursor("cursor-1");
  auto paged = send(*router, "GET", "/tasks?q=two&track=arrays&lang=th", {cookie()});
  expect(contains(paged.body, "cursor=cursor-1") && contains(paged.body, "q=two") &&
             contains(paged.body, "track=arrays") && contains(paged.body, "lang=th"),
         "next link preserves search, track and locale");
  backend->set_tasks_next_cursor("");

  auto solver = send(*router, "GET", "/tasks/two-sum", {cookie()});
  expect(solver.status == 200, "problem solver renders");
  expect_html_security(solver, "problem solver");
  expect(contains(solver.body, "<math display=\"block\">"), "native mathml in statement");
  expect(contains(solver.body, "class=\"statement mt-6\"") &&
             contains(solver.body, "lang=\"en\""),
         "statement wrapper with language");
  expect(no_inline_style(solver.body) && only_external_scripts(solver.body),
         "solver has no inline style or inline script");
  expect(contains(solver.body, "<form id=\"submission-form\" method=\"post\" action=\"/submissions\""),
         "submission form posts");
  expect(contains(solver.body, "name=\"source\"") && contains(solver.body, "data-island=\"editor\"") &&
             contains(solver.body, "src=\"/static/island.js\"") &&
             contains(solver.body, "src=\"/static/verdict.js\"") &&
             contains(solver.body, "src=\"/static/forms.js\"") &&
             contains(solver.body, "href=\"/static/gateway.css\""),
         "islands and assets referenced");
  expect(contains(solver.body, ">C++</option>") &&
             contains(solver.body, ">Rust</option>") &&
             !contains(solver.body, ">cpp</option>"),
         "language select uses display labels");
  expect(contains(solver.body, "Write or paste your solution here") &&
             !contains(solver.body, "editor island"),
         "source help is learner-facing");
  expect(contains(solver.body, "Difficulty Easy") &&
             !contains(solver.body, "Difficulty easy"),
         "solver difficulty uses display label");
  expect(contains(solver.body, "aria-live=\"polite\"") &&
             contains(solver.body, "id=\"verdict-panel\""),
         "verdict panel live region");
  expect(contains(solver.body, "Submit your solution to see judge results.") &&
             !contains(solver.body, "Waiting for judge results."),
         "fresh solver page invites submission instead of waiting");
  expect(contains(solver.body, "name=\"idempotency_key\"") &&
             contains(solver.body, "aria-labelledby=\"source-label\"") &&
             contains(solver.body, "id=\"source-label\""),
         "submission form carries idempotency key and textarea label wiring");
  const std::size_t form_start = solver.body.find("<form id=\"submission-form\"");
  const std::size_t form_end = solver.body.find("</form>", form_start);
  expect(form_start != std::string::npos && form_end != std::string::npos &&
             !contains(std::string_view(solver.body).substr(form_start, form_end - form_start),
                       "<script"),
         "submission form has no script dependency");

  cms::gateway::TaskDetail literal;
  literal.slug = "literal-text";
  literal.title = "Literal text";
  literal.locale = "en";
  literal.statement_html =
      "<p>Write style= and javascript: as ordinary words in the statement.</p>"
      "<math display=\"inline\"><mi>x</mi></math>";
  literal.languages = {"cpp"};
  backend->add_task(literal);
  auto literal_page = send(*router, "GET", "/tasks/literal-text", {cookie()});
  expect(literal_page.status == 200 &&
             contains(literal_page.body, "Write style= and javascript:") &&
             !contains(literal_page.body, "could not be rendered safely") &&
             no_inline_style(literal_page.body),
         "statement text with literal style= and javascript: is accepted");

  cms::gateway::TaskDetail locale_task;
  locale_task.slug = "th-locale";
  locale_task.title = "Thai task";
  locale_task.locale = "th";
  locale_task.statement_html = "<p>เนื้อหา</p>";
  locale_task.languages = {"cpp"};
  locale_task.examples = {cms::gateway::ExampleCase{"in\n", "out\n"}};
  backend->add_task(locale_task);
  auto locale_page = send(*router, "GET", "/tasks/th-locale?lang=en", {cookie()});
  expect(locale_page.status == 200 &&
             header_of(locale_page, "Content-Language") == "th" &&
             contains(locale_page.body, "lang=\"th\"") &&
             contains(locale_page.body, "<h3 class=\"mt-4 text-base\">Example</h3>") &&
             !contains(locale_page.body, "<div lang=\"th\">"),
         "task content locale drives rendered language and Content-Language");

  cms::gateway::TaskDetail fallback_task;
  fallback_task.slug = "fallback-empty";
  fallback_task.title = "Fallback task";
  fallback_task.locale = "";
  fallback_task.statement_html = "<p>Fallback</p>";
  fallback_task.languages = {"cpp"};
  backend->add_task(fallback_task);
  auto fallback_page = send(*router, "GET", "/tasks/fallback-empty?lang=th", {cookie()});
  expect(fallback_page.status == 200 &&
             header_of(fallback_page, "Content-Language") == "en" &&
             contains(fallback_page.body, "lang=\"en\">Fallback task</h1>"),
         "empty task locale normalizes to en for header and renderer");
  cms::gateway::TaskDetail other_locale_task = fallback_task;
  other_locale_task.slug = "fallback-other";
  other_locale_task.title = "Other locale task";
  other_locale_task.locale = "fr";
  backend->add_task(other_locale_task);
  auto other_locale_page =
      send(*router, "GET", "/tasks/fallback-other?lang=en", {cookie()});
  expect(other_locale_page.status == 200 &&
             header_of(other_locale_page, "Content-Language") == "en" &&
             contains(other_locale_page.body, "lang=\"en\">Other locale task</h1>"),
         "unsupported task locale normalizes to en for header and renderer");

  cms::gateway::TaskDetail malicious;
  malicious.slug = "xss-task";
  malicious.title = "<script>alert(1)</script>";
  malicious.locale = "en";
  malicious.statement_html = "<p>safe</p><script>alert(2)</script>";
  malicious.languages = {"cpp"};
  backend->add_task(malicious);
  auto xss = send(*router, "GET", "/tasks/xss-task", {cookie()});
  expect(xss.status == 200 && !contains(xss.body, "<script>alert(1)") &&
             !contains(xss.body, "<script>alert(2)") &&
             contains(xss.body, "&lt;script&gt;alert(1)&lt;/script&gt;") &&
             contains(xss.body, "could not be rendered safely"),
         "xss title escaped and unsafe statement withheld");
  auto missing = send(*router, "GET", "/tasks/nope", {cookie()});
  expect(missing.status == 404 && contains(missing.body, "Sign out") &&
             contains(missing.body, "href=\"/classrooms\""),
         "missing task 404 respects session");

  auto no_csrf = send(*router, "POST", "/submissions", {cookie(), origin()},
                      "task_slug=two-sum&language=cpp&source=int+main()%7B%7D");
  expect(no_csrf.status == 403, "submission without CSRF refused");
  auto hx_csrf = send(*router, "POST", "/submissions",
                      {cookie(), origin(), Header{"HX-Request", "true"}},
                      "task_slug=two-sum&language=cpp&source=x");
  expect(hx_csrf.status == 403 && contains(hx_csrf.body, "role=\"alert\"") &&
             contains(hx_csrf.body, "id=\"verdict-panel\"") && !contains(hx_csrf.body, "<html"),
         "htmx error returns visible alert fragment with proper status");
  auto cross_site = send(*router, "POST", "/submissions",
                         {cookie(), origin(), csrf(), Header{"Sec-Fetch-Site", "cross-site"}},
                         "task_slug=two-sum&language=cpp&source=int+main()%7B%7D");
  expect(cross_site.status == 403, "cross-site submission refused");
  auto submitted = send(*router, "POST", "/submissions",
                        {cookie(), origin(), csrf(), Header{"Idempotency-Key", "key-1"}},
                        "task_slug=two-sum&language=cpp&source=int+main()%7B%7D");
  expect(submitted.status == 303 && header_of(submitted, "Location") == "/submissions/sub-1",
         "non-htmx submission redirects with 303 PRG to submission page");
  expect(backend->submissions_created() == 1, "backend received one submission");
  auto duplicate = send(*router, "POST", "/submissions",
                        {cookie(), origin(), csrf(), Header{"Idempotency-Key", "key-1"}},
                        "task_slug=two-sum&language=cpp&source=int+main()%7B%7D");
  expect(duplicate.status == 303 && header_of(duplicate, "Location") == "/submissions/sub-1" &&
             backend->submissions_created() == 1,
         "duplicate idempotency key returns same submission");
  auto conflict = send(*router, "POST", "/submissions",
                       {cookie(), origin(), csrf(), Header{"Idempotency-Key", "key-1"}},
                       "task_slug=two-sum&language=cpp&source=different");
  expect(conflict.status == 409 &&
             contains(conflict.body, "conflicts with the current state"),
         "idempotency key reuse with a different request is refused");
  const std::size_t before_new_key = backend->submissions_created();
  auto resubmitted = send(*router, "POST", "/submissions",
                          {cookie(), origin(), csrf(), Header{"Idempotency-Key", "key-2"}},
                          "task_slug=two-sum&language=cpp&source=int+main()%7Breturn+0%3B%7D");
  expect(resubmitted.status == 303 &&
             header_of(resubmitted, "Location") != "/submissions/sub-1" &&
             backend->submissions_created() == before_new_key + 1,
         "resubmission with a rotated idempotency key is accepted");
  auto retry_resubmitted = send(*router, "POST", "/submissions",
                                {cookie(), origin(), csrf(),
                                 Header{"Idempotency-Key", "key-2"}},
                                "task_slug=two-sum&language=cpp&source=int+main()%7Breturn+0%3B%7D");
  expect(retry_resubmitted.status == 303 &&
             header_of(retry_resubmitted, "Location") ==
                 header_of(resubmitted, "Location") &&
             backend->submissions_created() == before_new_key + 1,
         "in-flight retry with the same idempotency key still dedupes");
  const std::size_t before_scoped = backend->submissions_created();
  backend->sign_in_as("01950000-0000-7000-8000-000000000017",
                      cms::gateway::ActorKind::learner, "scope-token");
  auto scoped = send(*router, "POST", "/submissions",
                     {cookie("scope-token"), origin(), csrf(),
                      Header{"Idempotency-Key", "key-1"}},
                     "task_slug=two-sum&language=cpp&source=int+main()%7B%7D");
  expect(scoped.status == 303 &&
             header_of(scoped, "Location") != "/submissions/sub-1" &&
             backend->submissions_created() == before_scoped + 1,
         "idempotency keys are scoped per principal");
  auto scoped_first = send(*router, "POST", "/submissions",
                           {cookie("scope-token"), origin(), csrf(),
                            Header{"Idempotency-Key", "scope-key"}},
                           "task_slug=two-sum&language=cpp&source=one");
  expect(scoped_first.status == 303, "scoped first submission accepted");
  auto scoped_task = send(*router, "POST", "/submissions",
                          {cookie("scope-token"), origin(), csrf(),
                           Header{"Idempotency-Key", "scope-key"}},
                          "task_slug=a-plus-b&language=cpp&source=one");
  auto scoped_language = send(*router, "POST", "/submissions",
                              {cookie("scope-token"), origin(), csrf(),
                               Header{"Idempotency-Key", "scope-key"}},
                              "task_slug=two-sum&language=python&source=one");
  expect(scoped_task.status == 409 && scoped_language.status == 409,
         "idempotency key rejects reuse across tasks and languages");
  const std::size_t before_concurrent = backend->submissions_created();
  std::vector<Response> concurrent_responses(4);
  std::vector<std::thread> workers;
  for (std::size_t index = 0; index < concurrent_responses.size(); ++index) {
    workers.emplace_back([&, index]() {
      concurrent_responses[index] =
          send(*router, "POST", "/submissions",
               {cookie(), origin(), csrf(), Header{"Idempotency-Key", "concurrent-key"}},
               "task_slug=two-sum&language=cpp&source=concurrent");
    });
  }
  for (std::thread& worker : workers) {
    worker.join();
  }
  bool concurrent_same = true;
  for (const Response& response : concurrent_responses) {
    concurrent_same = concurrent_same && response.status == 303 &&
                      header_of(response, "Location") ==
                          header_of(concurrent_responses.front(), "Location");
  }
  expect(concurrent_same && backend->submissions_created() == before_concurrent + 1,
         "concurrent duplicate POSTs create one submission");
  auto htmx = send(*router, "POST", "/submissions",
                   {cookie(), origin(), csrf(), Header{"HX-Request", "true"}},
                   "task_slug=two-sum&language=python&source=print(1)");
  expect(htmx.status == 201 && contains(htmx.body, "id=\"verdict-panel\"") &&
             contains(htmx.body, "data-stream=\"/submissions/sub-") &&
             contains(htmx.body, "/stream\"") &&
             !contains(htmx.body, "<html"),
         "htmx submission returns live verdict fragment");
  auto bad_language = send(*router, "POST", "/submissions", {cookie(), origin(), csrf()},
                           "task_slug=two-sum&language=cobol&source=x");
  expect(bad_language.status == 400 &&
             contains(bad_language.body, "The request contains invalid input.") &&
             !contains(bad_language.body, "invalid submission"),
         "backend validation message mapped to fixed public text");
  auto no_source = send(*router, "POST", "/submissions", {cookie(), origin(), csrf()},
                        "task_slug=two-sum&language=cpp&source=");
  expect(no_source.status == 400, "empty source is 400");
  auto hx_too_large = send(*router, "POST", "/submissions",
                           {cookie(), origin(), csrf(), Header{"HX-Request", "true"}},
                           std::string("task_slug=two-sum&language=cpp&source=") +
                               std::string(2000000, 'a'));
  expect(hx_too_large.status == 413 && contains(hx_too_large.body, "role=\"alert\""),
         "htmx oversized submission returns 413 alert fragment");

  auto status_page = send(*router, "GET", "/submissions/sub-1", {cookie()});
  expect(status_page.status == 200 && contains(status_page.body, "Status: Finished") &&
             contains(status_page.body, "Verdict: Accepted. Score: 100 / 100.") &&
             contains(status_page.body, "Verdict tests") &&
             !contains(status_page.body, "run-1"),
         "submission status formats labels and hides run id");
  auto stream = send(*router, "GET", "/submissions/sub-1/stream", {cookie()});
  expect(stream.status == 200 && stream.is_sse &&
             contains(stream.content_type, "text/event-stream") &&
             contains(header_of(stream, "Cache-Control"), "no-cache") &&
             stream.sse_topic == "cms.judge.events.submission.run-1" &&
             stream.sse_session == "session:test-session" && stream.sse_after_seq == 0 &&
             contains(stream.sse_snapshot, "\"tests\":[") &&
             contains(stream.sse_snapshot, "\"state\":\"finished\""),
         "submission SSE route binds credential session key and snapshot bootstrap");
  auto resumed = send(*router, "GET", "/submissions/sub-1/stream",
                      {cookie(), Header{"Last-Event-ID", "run-1:4"}});
  expect(resumed.status == 200 && resumed.is_sse && resumed.sse_after_seq == 4,
         "Last-Event-ID cursor reaches the SSE route");
  auto mismatched = send(*router, "GET", "/submissions/sub-1/stream",
                         {cookie(), Header{"Last-Event-ID", "other-run:4"}});
  expect(mismatched.status == 200 && mismatched.sse_after_seq == 0,
         "Last-Event-ID from another job is ignored");
  auto query_cursor = send(*router, "GET", "/submissions/sub-1/stream?after_event_seq=7",
                           {cookie()});
  expect(query_cursor.status == 200 && query_cursor.sse_after_seq == 7,
         "after_event_seq query cursor reaches the SSE route");
  auto bad_cursor = send(*router, "GET", "/submissions/sub-1/stream?cursor=not-a-number",
                         {cookie()});
  expect(bad_cursor.status == 200 && bad_cursor.sse_after_seq == 0,
         "malformed cursor falls back to zero");
  auto missing_stream = send(*router, "GET", "/submissions/unknown/stream", {cookie()});
  expect(missing_stream.status == 404, "unknown submission stream is 404");

  backend->sign_in_as("01950000-0000-7000-8000-000000000016",
                      cms::gateway::ActorKind::learner, "other-token");
  auto other_stream =
      send(*router, "GET", "/submissions/sub-1/stream", {cookie("other-token")});
  expect(other_stream.status == 403 && contains(other_stream.body, "permission"),
         "cross-principal submission stream refused");

  backend->sign_in();
  backend->set_session_rotation("test-session", "rotated-session");
  auto stream_before = send(*router, "GET", "/submissions/sub-1/stream", {cookie()});
  auto stream_after =
      send(*router, "GET", "/submissions/sub-1/stream", {cookie("rotated-session")});
  expect(stream_before.status == 200 && stream_after.status == 200 &&
             stream_before.sse_session == stream_after.sse_session &&
             stream_before.sse_session == "session:test-session",
         "session rotation preserves the stable hub session key");
  cms::gateway::JudgeStreamHub rotation_hub(4, 8);
  auto first_reservation = rotation_hub.reserve(stream_before.sse_session, "rotation-topic", 0);
  auto second_reservation = rotation_hub.reserve(stream_after.sse_session, "rotation-topic", 0);
  expect(first_reservation.has_value() && second_reservation.has_value(),
         "rotated session keeps per-session cap and topic ownership");
  rotation_hub.release(*first_reservation);
  rotation_hub.release(*second_reservation);

  backend->set_tasks({});
  auto default_empty = send(*router, "GET", "/tasks", {cookie()});
  expect(default_empty.status == 200 && contains(default_empty.body, "No tasks are available yet."),
         "default empty state copy is truthful");
}

void test_api_routes() {
  auto backend = std::make_unique<FakeBackend>();
  backend->sign_in();
  backend->accept_api_token();
  auto router = std::make_unique<GatewayRouter>(backend->services(), test_config());

  auto unauth = send(*router, "GET", "/api/v1/tasks");
  expect(unauth.status == 401 &&
             contains(unauth.body, "\"error\":{\"code\":\"unauthenticated\"") &&
             header_contains(unauth, "WWW-Authenticate", "Bearer"),
         "API without credential is 401 JSON with challenge");
  auto scheme = send(*router, "GET", "/api/v1/tasks",
                     {Header{"Authorization", "Basic dXNlcjpwYXNz"}, cookie()});
  expect(scheme.status == 401 && header_contains(scheme, "WWW-Authenticate", "Bearer"),
         "unsupported Authorization scheme rejected without cookie fallback");
  auto empty_bearer = send(*router, "GET", "/api/v1/tasks", {Header{"Authorization", "Bearer "}});
  expect(empty_bearer.status == 401 && header_contains(empty_bearer, "WWW-Authenticate", "Bearer"),
         "empty bearer is 401 with challenge");
  auto bad_bearer = send(*router, "GET", "/api/v1/tasks", {bearer("wrong")});
  expect(bad_bearer.status == 401 && header_contains(bad_bearer, "WWW-Authenticate", "Bearer"),
         "invalid bearer is 401 with challenge");
  auto empty_header =
      send(*router, "GET", "/api/v1/tasks", {Header{"Authorization", ""}, cookie()});
  expect(empty_header.status == 401 &&
             header_contains(empty_header, "WWW-Authenticate", "Bearer") &&
             !contains(empty_header.body, "\"items\""),
         "present-but-empty Authorization header rejects without cookie fallback");
  auto auth_method = send(*router, "POST", "/auth", {});
  expect(auth_method.status == 405 && header_of(auth_method, "Allow") == "GET",
         "/auth non-GET returns 405 with Allow GET");
  auto submission_method = send(*router, "POST", "/api/v1/submissions/sub-1", {bearer()});
  expect(submission_method.status == 405 &&
             header_of(submission_method, "Allow") == "GET",
         "API submission status non-GET returns 405 Allow GET");
  auto classroom_method =
      send(*router, "POST", "/api/v1/classrooms/class-1/grades", {bearer()});
  expect(classroom_method.status == 405 &&
             header_of(classroom_method, "Allow") == "GET",
         "API classroom tab non-GET returns 405 Allow GET");

  auto list = send(*router, "GET", "/api/v1/tasks", {bearer()});
  expect(list.status == 200 && contains(header_of(list, "Content-Type"), "application/json") &&
             contains(list.body, "\"slug\":\"two-sum\"") &&
             header_of(list, "Content-Language") == "en" &&
             contains(header_of(list, "Content-Security-Policy"), "default-src 'none'") &&
             !contains(header_of(list, "Content-Security-Policy"), "unsafe-inline"),
         "API task list JSON and CSP");
  auto list_thai = send(*router, "GET", "/api/v1/tasks?lang=th", {bearer()});
  expect(list_thai.status == 200 && header_of(list_thai, "Content-Language") == "th",
         "API JSON Content-Language follows rendered locale th");
  auto detail_thai = send(*router, "GET", "/api/v1/tasks/two-sum?lang=th", {bearer()});
  expect(detail_thai.status == 200 && header_of(detail_thai, "Content-Language") == "th" &&
             contains(detail_thai.body, "\"locale\":\"th\""),
         "API th detail carries matching Content-Language and localized body");
  auto detail_english = send(*router, "GET", "/api/v1/tasks/two-sum", {bearer()});
  expect(detail_english.status == 200 &&
             header_of(detail_english, "Content-Language") == "en" &&
             contains(detail_english.body, "\"locale\":\"en\""),
         "API en detail carries en Content-Language");
  backend->set_actor_locale("th");
  auto list_actor = send(*router, "GET", "/api/v1/tasks", {bearer()});
  expect(list_actor.status == 200 && header_of(list_actor, "Content-Language") == "th",
         "API actor locale th drives Content-Language");
  backend->set_actor_locale("en");
  auto detail = send(*router, "GET", "/api/v1/tasks/two-sum", {bearer()});
  expect(detail.status == 200 && contains(detail.body, "\"statement_html\":") &&
             contains(detail.body, "<math display=\\\"block\\\">") &&
             no_inline_style(detail.body),
         "API task detail JSON");
  auto api_missing = send(*router, "GET", "/api/v1/tasks/nope", {bearer()});
  expect(api_missing.status == 404 &&
             contains(api_missing.body, "\"error\":{\"code\":\"not_found\"") &&
             contains(api_missing.body, "The requested item was not found."),
         "API missing resource JSON fixed message");
  auto created = send(*router, "POST", "/api/v1/submissions", {bearer()},
                      "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"int main(){}\"}");
  expect(created.status == 201 && contains(created.body, "\"submission_id\":\"sub-1\"") &&
             contains(created.body, "\"stream_url\":\"/api/v1/submissions/sub-1/stream\"") &&
             !contains(created.body, "stream_topic") && !contains(created.body, "cms.judge") &&
             header_of(created, "Location") == "/api/v1/submissions/sub-1",
         "API accepted JSON hides internal stream topic");
  auto duplicate = send(*router, "POST", "/api/v1/submissions",
                        {bearer(), Header{"Idempotency-Key", "api-key-1"}},
                        "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"x\"}");
  auto duplicate_again = send(*router, "POST", "/api/v1/submissions",
                              {bearer(), Header{"Idempotency-Key", "api-key-1"}},
                              "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"x\"}");
  expect(duplicate.status == 201 && duplicate_again.status == 201 &&
             duplicate.body == duplicate_again.body,
         "API idempotency key returns identical response");
  auto api_conflict = send(*router, "POST", "/api/v1/submissions",
                           {bearer(), Header{"Idempotency-Key", "api-key-1"}},
                           "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"other\"}");
  expect(api_conflict.status == 409, "API idempotency key mismatch is 409");
  auto bad_json = send(*router, "POST", "/api/v1/submissions", {bearer()}, "{bad");
  expect(bad_json.status == 400 && contains(bad_json.body, "invalid_json"),
         "API malformed JSON is 400");
  auto cookie_no_csrf = send(*router, "POST", "/api/v1/submissions", {cookie()},
                             "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"x\"}");
  expect(cookie_no_csrf.status == 403, "API cookie POST requires CSRF");
  auto cookie_wrong_csrf = send(*router, "POST", "/api/v1/submissions",
                                {cookie(), origin(), csrf("wrong-token")},
                                "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"x\"}");
  expect(cookie_wrong_csrf.status == 403, "API cookie POST rejects wrong CSRF token");
  auto cookie_post = send(*router, "POST", "/api/v1/submissions", {cookie(), origin(), csrf()},
                          "{\"task_slug\":\"two-sum\",\"language\":\"cpp\",\"source\":\"x\"}");
  expect(cookie_post.status == 201, "API cookie POST with CSRF succeeds");
  auto status = send(*router, "GET", "/api/v1/submissions/sub-1", {bearer()});
  expect(status.status == 200 && contains(status.body, "\"tests\":[") &&
             contains(status.body, "\"verdict\":\"ok\"") &&
             !contains(status.body, "stream_topic") && !contains(status.body, "cms.judge"),
         "API submission status JSON uses schema verdict and hides topic");
  auto api_stream = send(*router, "GET", "/api/v1/submissions/sub-1/stream", {bearer()});
  expect(api_stream.status == 200 && api_stream.is_sse &&
             api_stream.sse_session == "api:cmsl_pat_test" &&
             api_stream.sse_after_seq == 0,
         "API SSE stream keyed by bearer credential");
  auto api_resumed =
      send(*router, "GET", "/api/v1/submissions/sub-1/stream",
           {bearer(), Header{"Last-Event-ID", "run-1:9"}});
  expect(api_resumed.status == 200 && api_resumed.is_sse &&
             api_resumed.sse_after_seq == 9,
         "API SSE stream honors Last-Event-ID cursor");
  auto preview = send(*router, "POST", "/api/v1/tasks/two-sum/statement/preview",
                      {cookie(), origin(), csrf()},
                      "markdown_source=x%5E2%2By&locale_tag=th");
  expect(preview.status == 200 &&
             contains(preview.body, "<div class=\"statement mt-6\"") &&
             contains(preview.body, "<math display=\"block\">") &&
             contains(preview.body, "lang=\"th\"") &&
             no_inline_style(preview.body) && !contains(preview.body, "<html") &&
             contains(header_of(preview, "Content-Security-Policy"), "style-src 'self'") &&
             header_of(preview, "Content-Language") == "th",
         "preview route returns CSP-safe sanitized MathML fragment with locale_tag");
  auto preview_get = send(*router, "GET", "/api/v1/tasks/two-sum/statement/preview", {cookie()});
  expect(preview_get.status == 405 && header_of(preview_get, "Allow") == "POST",
         "preview route refuses non-POST");
  auto preview_empty = send(*router, "POST", "/api/v1/tasks/two-sum/statement/preview",
                            {cookie(), origin(), csrf()}, "markdown_source=");
  expect(preview_empty.status == 400, "preview route requires statement source");
  for (const std::string_view tab : {"assignments", "people", "grades", "similarity"}) {
    auto response = send(*router, "GET",
                         "/api/v1/classrooms/class-1/" + std::string(tab), {bearer()});
    expect(response.status == 200 && contains(response.body, "\"items\":["),
           "API classroom JSON " + std::string(tab));
  }
  backend->sign_in(cms::gateway::ActorKind::admin);
  backend->accept_api_token("admin-pat");
  auto admin_bearer = send(*router, "GET", "/api/v1/admin/overview", {bearer("admin-pat")});
  expect(admin_bearer.status == 403 && contains(admin_bearer.body, "step_up_required") &&
             contains(admin_bearer.body, "interactive step-up"),
         "bearer token cannot satisfy admin step-up");
  auto admin_cookie_no_step = send(*router, "GET", "/api/v1/admin/overview", {cookie()});
  expect(admin_cookie_no_step.status == 403 &&
             contains(admin_cookie_no_step.body, "step_up_required"),
         "cookie admin API requires step-up");
  auto elevated = send(*router, "POST", "/auth/step-up", {cookie(), origin(), csrf()},
                       "code=123456&next=%2Fadmin");
  expect(elevated.status == 303, "admin cookie step-up");
  auto admin_cookie = send(*router, "GET", "/api/v1/admin/overview", {cookie()});
  expect(admin_cookie.status == 200 &&
             contains(admin_cookie.body, "\"active_accounts\":42"),
         "admin API overview works through step-up cookie session");
}

void test_classroom_and_admin_routes() {
  auto backend = std::make_unique<FakeBackend>();
  backend->sign_in(cms::gateway::ActorKind::teacher);
  auto router = std::make_unique<GatewayRouter>(backend->services(), test_config());

  auto index = send(*router, "GET", "/classrooms", {cookie()});
  expect(index.status == 200 && contains(index.body, "Algorithms 101") &&
             contains(index.body, "href=\"/classrooms/class-1/stream\""),
         "classroom index lists classrooms");
  auto stream = send(*router, "GET", "/classrooms/class-1/stream", {cookie()});
  expect(stream.status == 200 && contains(stream.body, "Algorithms 101") &&
             contains(stream.body, "<strong>Algorithms 101</strong>") &&
             contains(stream.body, "Post announcement") &&
             contains(stream.body, "data-confirm=\"Post this announcement") &&
             contains(stream.body, "aria-current=\"page\"") &&
             contains(stream.body, "src=\"/static/forms.js\""),
         "classroom stream page renders announcements, confirmation and teacher form");
  expect(contains(stream.body, "Plain text or simple HTML") &&
             only_external_scripts(stream.body) && no_inline_style(stream.body),
         "announcement help is learner/teacher-facing");
  expect(contains(stream.body, "<div class=\"table-wrap\">") || !contains(stream.body, "<table"),
         "classroom stream has no unwrapped table");
  auto stream_thai = send(*router, "GET", "/classrooms/class-1/stream?lang=th", {cookie()});
  expect(stream_thai.status == 200 &&
             header_of(stream_thai, "Content-Language") == "en" &&
             contains(stream_thai.body, "<p lang=\"en\">Weekly lessons and practice.</p>") &&
             contains(stream_thai.body, "<h2 class=\"text-base\" lang=\"en\">Welcome</h2>"),
         "classroom content language comes from data, not request locale");
  backend->set_classroom_language("th");
  auto stream_language_th = send(*router, "GET", "/classrooms/class-1/stream", {cookie()});
  expect(stream_language_th.status == 200 &&
             header_of(stream_language_th, "Content-Language") == "th" &&
             contains(stream_language_th.body, "lang=\"th\">Algorithms 101</h1>") &&
             contains(stream_language_th.body, "<p lang=\"th\">Weekly lessons"),
         "classroom stream language th drives header and body");
  for (const std::string_view tab : {"assignments", "people", "grades", "similarity"}) {
    auto tab_page =
        send(*router, "GET", "/classrooms/class-1/" + std::string(tab), {cookie()});
    expect(tab_page.status == 200 &&
               header_of(tab_page, "Content-Language") == "th" &&
               contains(tab_page.body, "lang=\"th\">Algorithms 101</h1>"),
           "classroom tab language matches stream language: " + std::string(tab));
  }
  backend->set_classroom_language("");
  auto empty_language = send(*router, "GET", "/classrooms/class-1/stream?lang=th", {cookie()});
  expect(empty_language.status == 200 &&
             header_of(empty_language, "Content-Language") == "en" &&
             contains(empty_language.body, "lang=\"en\">Algorithms 101</h1>") &&
             !contains(empty_language.body, "lang=\"th\">Algorithms 101</h1>"),
         "empty classroom language normalizes to en for header and body");
  backend->set_classroom_language("en");
  for (const std::string_view tab : {"assignments", "people", "grades", "similarity"}) {
    auto page = send(*router, "GET", "/classrooms/class-1/" + std::string(tab), {cookie()});
    expect(page.status == 200 && contains(page.body, "<table") &&
               contains(page.body, "scope=\"col\"") && contains(page.body, "<caption"),
           "classroom " + std::string(tab) + " has accessible captioned table");
    expect(contains(page.body, "<div class=\"table-wrap\"><table") ||
               contains(page.body, "<div class=\"table-wrap\">\n") ||
               contains(page.body, "class=\"table-wrap\""),
           "classroom " + std::string(tab) + " table is wrapped for reflow");
    expect(no_inline_style(page.body) && only_external_scripts(page.body),
           "classroom " + std::string(tab) + " has no inline style or script");
  }
  auto assignments = send(*router, "GET", "/classrooms/class-1/assignments", {cookie()});
  expect(contains(assignments.body, "Open task") &&
             contains(assignments.body, "2026-02-01 00:00 UTC") &&
             contains(assignments.body, "Not graded") &&
             !contains(assignments.body, ">two-sum<"),
         "assignments formats dates and links tasks");
  auto people = send(*router, "GET", "/classrooms/class-1/people", {cookie()});
  expect(contains(people.body, "Teacher") && contains(people.body, "Learner") &&
             !contains(people.body, ">learner<"),
         "people page maps role labels");
  auto similarity = send(*router, "GET", "/classrooms/class-1/similarity", {cookie()});
  expect(contains(similarity.body, "Winnowing fingerprints") &&
             contains(similarity.body, "91%") && !contains(similarity.body, "sub-1"),
         "similarity page hides raw ids and maps method labels");

  auto missing_class = send(*router, "GET", "/classrooms/unknown/stream", {cookie()});
  expect(missing_class.status == 404, "unknown classroom is 404");
  auto encoded_class = send(*router, "GET", "/classrooms/class%2D1/stream", {cookie()});
  expect(encoded_class.status == 200, "percent-encoded safe id accepted");
  auto bad_class = send(*router, "GET", "/classrooms/class%0D%0A1/stream", {cookie()});
  expect(bad_class.status == 400, "control characters in path refused");
  auto slash_class = send(*router, "GET", "/classrooms/class%2F1/stream", {cookie()});
  expect(slash_class.status == 400, "encoded slash in path refused");

  auto posted = send(*router, "POST", "/classrooms/class-1/announcements",
                     {cookie(), origin(), csrf()}, "title=Hello&body=%3Cp%3EHi%3C%2Fp%3E");
  expect(posted.status == 303 &&
             header_of(posted, "Location") == "/classrooms/class-1/stream",
         "teacher announcement redirects after post");
  expect(backend->announcements_posted() == 1, "announcement posted once");
  auto unsafe = send(*router, "POST", "/classrooms/class-1/announcements",
                     {cookie(), origin(), csrf()},
                     "title=Keep+me&body=%3Cscript%3Ealert(1)%3C%2Fscript%3E");
  expect(unsafe.status == 400 && contains(unsafe.body, "could not be posted") &&
             contains(unsafe.body, "value=\"Keep me\"") &&
             contains(unsafe.body, "&lt;script&gt;alert(1)&lt;/script&gt;") &&
             contains(unsafe.body, "role=\"alert\"") &&
             count_of(unsafe.body, "role=\"alert\"") == 1,
         "invalid announcement shows teacher feedback with preserved draft");
  expect(backend->announcements_posted() == 1, "invalid announcement not counted");
  backend->set_announcement_body("<p>ok</p><script>alert(9)</script>");
  auto withheld = send(*router, "GET", "/classrooms/class-1/stream", {cookie()});
  expect(withheld.status == 200 && !contains(withheld.body, "<script>alert(9)") &&
             contains(withheld.body, "could not be rendered safely") &&
             contains(withheld.body, "Ask the author to repost"),
         "unsafe stored announcement shows teacher recovery feedback");
  backend->set_announcement_body("<p>Welcome <strong>back</strong>.</p>");
  backend->sign_in(cms::gateway::ActorKind::learner);
  auto learner_stream = send(*router, "GET", "/classrooms/class-1/stream", {cookie()});
  expect(learner_stream.status == 200 && !contains(learner_stream.body, "Post announcement"),
         "learner sees no announcement form");

  backend->sign_in(cms::gateway::ActorKind::admin);
  auto admin_thai = send(*router, "GET", "/admin?lang=th", {cookie()});
  expect(admin_thai.status == 303 &&
             header_of(admin_thai, "Location") ==
                 "/auth/step-up?next=%2Fadmin%3Flang%3Dth&lang=th",
         "admin step-up redirect preserves locale");
  auto admin_learner = send(*router, "GET", "/admin", {cookie()});
  expect(admin_learner.status == 303 &&
             header_of(admin_learner, "Location") == "/auth/step-up?next=%2Fadmin",
         "admin requires step-up");
  auto elevated = send(*router, "POST", "/auth/step-up",
                       {cookie(), origin(), csrf(), Header{"Host", "example.org"}},
                       "code=123456&next=%2Fadmin");
  expect(elevated.status == 303, "admin step-up succeeds");
  auto overview = send(*router, "GET", "/admin", {cookie()});
  expect(overview.status == 200 && contains(overview.body, "Admin control panel") &&
             contains(overview.body, "href=\"/classrooms\"") &&
             contains(overview.body, "href=\"/admin\"") &&
             contains(overview.body, "aria-current=\"page\"") &&
             contains(overview.body, "Operational") &&
             !contains(overview.body, ">ok<") &&
             contains(overview.body, "nav-user"),
         "admin overview renders shell nav with classrooms and admin active state");
  expect_html_security(overview, "admin overview");
  auto accounts = send(*router, "GET", "/admin/accounts", {cookie()});
  expect(accounts.status == 200 && contains(accounts.body, "Guest Lecturer") &&
             contains(accounts.body, "Pending approval") &&
             contains(accounts.body, "Administrator") &&
             contains(accounts.body, "scope=\"col\"") &&
             contains(accounts.body, "aria-current=\"page\""),
         "admin accounts maps roles/status and current nav");
  auto settings = send(*router, "GET", "/admin/settings", {cookie()});
  expect(settings.status == 200 && contains(settings.body, "approval.default_on"),
         "admin settings table renders");
  auto audit = send(*router, "GET", "/admin/audit", {cookie()});
  expect(audit.status == 200 && contains(audit.body, "Configuration applied") &&
             contains(audit.body, "2026-01-10 08:00 UTC") &&
             !contains(audit.body, "config.apply") && !contains(audit.body, ">a-2<"),
         "admin audit maps actions/targets/dates");
  backend->sign_in(cms::gateway::ActorKind::learner);
  auto admin_denied = send(*router, "GET", "/admin", {cookie()});
  expect(admin_denied.status == 403 && contains(admin_denied.body, "Sign out") &&
             contains(admin_denied.body, "href=\"/classrooms\""),
         "admin denial respects signed-in session");
}

void test_tokens_and_assets() {
  const std::string web_root = CMS_GATEWAY_WEB_ROOT;
  const std::string tokens = read_file(web_root + "/tokens.css");
  expect(!tokens.empty(), "tokens.css exists");
  expect(contains(tokens, "--lh: 1.7") && contains(tokens, "--lh-tight: 1.5"),
         "Thai line-height tokens");
  expect(!contains(tokens, "text-transform: uppercase;") &&
             contains(tokens, "text-transform: none") &&
             contains(tokens, "font-synthesis: none") &&
             !contains(tokens, "unicode-range:") &&
             contains(tokens, "Arundina Sans Mono"),
         "Thai token invariants");
  const std::string gateway_css = read_file(web_root + "/public/gateway.css");
  expect(!gateway_css.empty(), "gateway.css exists");
  expect(!contains(gateway_css, "#"), "gateway.css has no colour literals");
  expect(contains(gateway_css, "--font-sans: var(--font-mono)") &&
             contains(gateway_css, "font-family: var(--font-mono)") &&
             contains(gateway_css, "line-height: var(--lh-tight)") &&
             contains(gateway_css, "font-weight: 400") &&
             contains(gateway_css, "letter-spacing: normal") &&
             contains(gateway_css, "border-radius: var(--radius)") &&
             contains(gateway_css, "min-height: 44px") &&
             contains(gateway_css, ":focus-visible") &&
             contains(gateway_css, "aria-current=\"page\""),
         "gateway.css typography, focus, radius and touch rules");
  expect(contains(gateway_css, ".statement") && contains(gateway_css, "overflow-x: auto") &&
             contains(gateway_css, "max-width: 68ch") &&
             contains(gateway_css, ".statement h1") &&
             contains(gateway_css, "font-size: var(--font-size-xl)") &&
             contains(gateway_css, ".table-wrap") &&
             contains(gateway_css, ".nav-user") &&
             contains(gateway_css, ".btn-sm") &&
             contains(gateway_css, "font-size: var(--font-size-sm)"),
         "statement styling present");
  expect(!contains(gateway_css, "font-size: 16px") &&
             contains(gateway_css, "--editor-font-size: var(--font-size)"),
         "type scale stays on token scale");
  const std::string app_css = read_file(web_root + "/public/app.css");
  if (!app_css.empty()) {
    expect(contains(app_css, ".btn") && contains(app_css, ".badge-success") &&
               contains(app_css, ".sr-only"),
           "built app.css contains gateway utility classes");
  }
  const std::string island = read_file(web_root + "/public/island.js");
  expect(!island.empty() && !contains(island, "sourceMappingURL"), "island asset current");
  expect(!read_file(web_root + "/public/island.LICENSE.txt").empty(), "island licence present");
  expect(!read_file(web_root + "/public/htmx.min.js").empty(), "htmx asset present");
  expect(!read_file(web_root + "/public/forms.js").empty(), "forms asset present");
  const std::string editor_source = read_file(web_root + "/island/editor.ts");
  expect(contains(editor_source, "HTMLTextAreaElement") &&
             contains(editor_source, "aria-labelledby") &&
             contains(editor_source, "aria-invalid") &&
             contains(editor_source, "var(--accent-soft)") &&
             contains(editor_source, "lineHeight: \"var(--lh)\"") &&
             !contains(editor_source, "#"),
         "editor island uses tokens, labels and textarea fallback");
  const std::string verdict_js = read_file(web_root + "/public/verdict.js");
  expect(contains(verdict_js, "htmx:afterSwap") && contains(verdict_js, "htmx:beforeSwap") &&
             contains(verdict_js, "shouldSwap = true") && contains(verdict_js, "textContent") &&
             contains(verdict_js, "wrong_format") && contains(verdict_js, "I18N") &&
             contains(verdict_js, "Connecting to the judge stream") &&
             contains(verdict_js, "addEventListener(\"open\""),
         "verdict.js rebinds after swap and maps verdict labels");
  const std::string auth_js = read_file(web_root + "/public/auth.js");
  expect(contains(auth_js, "does not support passkeys") && contains(auth_js, "next=") &&
             contains(auth_js, "Waiting for passkey") &&
             contains(auth_js, "Passkey prompt was cancelled") &&
             contains(auth_js, "isCancellation"),
         "auth.js handles unsupported passkey and next");
  const std::string forms_js = read_file(web_root + "/public/forms.js");
  expect(contains(forms_js, "data-confirm") && contains(forms_js, "aria-disabled") &&
             contains(forms_js, "idempotency_key") &&
             contains(forms_js, "htmx:beforeRequest"),
         "forms.js confirm and busy state");
  const std::string htmx_bundle = read_file(web_root + "/public/htmx.min.js");
  expect(contains(htmx_bundle, "2.0.4") && contains(htmx_bundle, "shouldSwap") &&
             contains(htmx_bundle, "isError") && contains(htmx_bundle, "xhr"),
         "vendored htmx is pinned 2.0.4 with classic swap/request detail fields");
  const auto verdict_events = listened_htmx_events(verdict_js);
  const auto form_events = listened_htmx_events(forms_js);
  expect(!verdict_events.empty() && !form_events.empty(),
         "gateway JS listens to htmx events");
  for (const std::string& event : verdict_events) {
    expect(contains(htmx_bundle, event), "verdict.js htmx event exists in bundle: " + event);
  }
  for (const std::string& event : form_events) {
    expect(contains(htmx_bundle, event), "forms.js htmx event exists in bundle: " + event);
  }
  expect(contains(read_file(web_root + "/public/htmx.LICENSE.txt"), "Zero-Clause BSD"),
         "htmx licence text present");
  const std::string htmx_provenance = read_file(web_root + "/public/htmx.PROVENANCE.txt");
  expect(contains(htmx_provenance, "htmx 2.0.4") &&
             contains(htmx_provenance,
                      "e209dda5c8235479f3166defc7750e1dbcd5a5c1808b7792fc2e6733768fb447"),
         "htmx provenance carries version and checksum");
  const std::string font = read_file(web_root + "/public/fonts/ArundinaSansMono.ttf");
  expect(!font.empty(), "Arundina font asset exists");
  const auto expected_permissions =
      std::filesystem::perms::owner_read | std::filesystem::perms::owner_write |
      std::filesystem::perms::group_read | std::filesystem::perms::others_read;
  std::error_code directory_error;
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(web_root + "/public", directory_error)) {
    if (directory_error) {
      break;
    }
    if (!entry.is_regular_file()) {
      continue;
    }
    expect(entry.status().permissions() == expected_permissions,
           "public asset mode is 0644: " + entry.path().filename().string());
  }
  expect(!directory_error, "public asset directory walk succeeds");

  auto backend = std::make_unique<FakeBackend>();
  backend->sign_in(cms::gateway::ActorKind::admin);
  auto router = std::make_unique<GatewayRouter>(backend->services(), test_config());
  std::vector<std::string> refs;
  auto collect = [&refs](const Response& response) {
    const auto page_refs = asset_refs(response.body);
    refs.insert(refs.end(), page_refs.begin(), page_refs.end());
  };
  collect(send(*router, "GET", "/auth/sign-in"));
  collect(send(*router, "GET", "/auth/passkey"));
  collect(send(*router, "GET", "/auth/oidc"));
  collect(send(*router, "GET", "/auth/totp", {Header{"Cookie", "__Host-cms_totp=challenge-1"}}));
  collect(send(*router, "GET", "/auth/step-up", {cookie()}));
  collect(send(*router, "GET", "/tasks", {cookie()}));
  collect(send(*router, "GET", "/tasks/two-sum", {cookie()}));
  collect(send(*router, "GET", "/classrooms", {cookie()}));
  collect(send(*router, "GET", "/classrooms/class-1/stream", {cookie()}));
  for (const std::string_view tab : {"assignments", "people", "grades", "similarity"}) {
    collect(send(*router, "GET", "/classrooms/class-1/" + std::string(tab), {cookie()}));
  }
  collect(send(*router, "GET", "/submissions/sub-1", {cookie()}));
  backend->sign_in(cms::gateway::ActorKind::admin);
  expect(send(*router, "POST", "/auth/step-up", {cookie(), origin(), csrf()},
              "code=123456&next=%2Fadmin")
                 .status == 303,
         "admin step-up for asset crawl");
  collect(send(*router, "GET", "/admin", {cookie()}));
  collect(send(*router, "GET", "/admin/accounts", {cookie()}));
  collect(send(*router, "GET", "/admin/settings", {cookie()}));
  collect(send(*router, "GET", "/admin/audit", {cookie()}));
  std::sort(refs.begin(), refs.end());
  refs.erase(std::unique(refs.begin(), refs.end()), refs.end());
  expect(!refs.empty(), "pages reference static assets");
  for (const std::string& ref : refs) {
    std::string path;
    if (ref.rfind("/static/", 0) == 0) {
      path = web_root + "/public/" + ref.substr(8);
    } else if (ref.rfind("/fonts/", 0) == 0) {
      path = web_root + "/public/fonts/" + ref.substr(7);
    }
    expect(file_exists(path), "referenced asset exists: " + ref);
  }
}

}  // namespace


class StubJudgeEventSource : public cms::gateway::JudgeEventSource {
 public:
  std::uint64_t subscribe(const std::string& topic, const std::string& submission_id,
                          const cms::gateway::SessionActor&, std::int64_t after_event_seq,
                          Callback callback) override {
    topic_ = topic;
    submission_id_ = submission_id;
    after_seqs_[topic] = after_event_seq;
    callbacks_[topic] = callback;
    const std::uint64_t id = next_id_++;
    callbacks_by_id_[id] = std::move(callback);
    ++subscribes;
    return id;
  }
  void unsubscribe(std::uint64_t) override { ++unsubscribes; }
  void emit(const cms::gateway::JudgeStreamEvent& event) {
    const auto it = callbacks_.find(event.topic);
    if (it != callbacks_.end() && it->second) {
      it->second(event);
    }
  }
  void emit_subscription(std::uint64_t id, const cms::gateway::JudgeStreamEvent& event) {
    const auto it = callbacks_by_id_.find(id);
    if (it != callbacks_by_id_.end() && it->second) {
      it->second(event);
    }
  }
  std::string topic_;
  std::string submission_id_;
  std::map<std::string, Callback> callbacks_;
  std::map<std::uint64_t, Callback> callbacks_by_id_;
  std::map<std::string, std::int64_t> after_seqs_;
  int subscribes{0};
  int unsubscribes{0};
  std::uint64_t next_id_{1};
};

void test_judge_bridge() {
  using cms::gateway::JudgeEventBridge;
  using cms::gateway::JudgeStreamEvent;
  using cms::gateway::JudgeStreamHub;
  using cms::gateway::SseEvent;
  JudgeStreamHub hub;
  auto source = std::make_shared<StubJudgeEventSource>();
  JudgeEventBridge bridge(hub, source);
  auto sink = std::make_shared<RecordingSink>();
  const std::string topic = "cms.judge.events.submission.run-1";
  auto subscribed = hub.subscribe("session-a", topic, sink, 0);
  expect(subscribed.has_value(), "bridge hub subscribe");
  cms::gateway::SessionActor actor;
  actor.principal_id = "p-1";
  actor.kind = cms::gateway::ActorKind::learner;
  bridge.watch(topic, "sub-1", actor);
  expect(source->subscribes == 1 && source->topic_ == topic &&
             source->submission_id_ == "sub-1" && source->after_seqs_[topic] == 0,
         "bridge watch subscribes source with topic, submission id and default cursor");
  bridge.watch(topic, "sub-1", actor);
  expect(source->subscribes == 1, "bridge watch is idempotent per topic");
  bridge.watch("cms.judge.events.submission.run-2", "sub-2", actor);
  expect(source->subscribes == 2, "bridge subscribes a second topic");
  source->emit(JudgeStreamEvent{topic, "run-1", "sub-1", "run-1", 4, "test_finished", 2, "ok",
                                12, 1024, "", 0.0, 0.0});
  expect(sink->frames.size() == 1 &&
             contains(sink->frames.back(), "event: test\n") &&
             contains(sink->frames.back(), "id: run-1:4\n") &&
             contains(sink->frames.back(), "\"index\":2") &&
             contains(sink->frames.back(), "\"verdict\":\"ok\"") &&
             contains(sink->frames.back(), "\"run_state\":\"running\""),
         "bridge maps test_finished to a test SSE frame");
  source->emit(JudgeStreamEvent{topic, "run-1", "sub-1", "run-1", 4, "test_finished", 3, "ok",
                                1, 2, "", 0.0, 0.0});
  expect(sink->frames.size() == 1, "bridge drops duplicate event sequence");
  source->emit(JudgeStreamEvent{topic, "run-1", "sub-1", "run-1", 5, "run_finished", 0, "ok",
                                0, 0, "", 100.0, 100.0});
  expect(sink->frames.size() == 2 &&
             contains(sink->frames.back(), "event: run\n") &&
             contains(sink->frames.back(), "\"run_state\":\"finished\""),
         "bridge maps run_finished to a run SSE frame");
  source->emit(JudgeStreamEvent{topic, "run-1", "sub-1", "run-1", 6, "system_failed", 0,
                                "system_failed", 0, 0, "sandbox failed", 0.0, 0.0});
  expect(sink->frames.size() == 3 &&
             contains(sink->frames.back(), "event: system_failed\n") &&
             contains(sink->frames.back(), "\"run_state\":\"failed\""),
         "bridge maps system_failed to failed state");
  source->emit(JudgeStreamEvent{topic, "run-1", "sub-1", "run-1", 7, "unknown_kind", 0, "ok",
                                0, 0, "", 0.0, 0.0});
  expect(sink->frames.size() == 3, "bridge ignores unknown judge event kinds");
  expect(!JudgeEventBridge::to_sse_event(JudgeStreamEvent{}).has_value(),
         "bridge to_sse_event rejects empty kind");
  hub.unsubscribe(*subscribed);
  bridge.tick();
  expect(source->unsubscribes == 2, "bridge tick unsubscribes ended topics");
  bridge.stop();
  expect(source->unsubscribes == 2, "bridge stop is idempotent after tick");

  JudgeStreamHub shared_hub;
  auto shared_source = std::make_shared<StubJudgeEventSource>();
  JudgeEventBridge shared_bridge(shared_hub, shared_source);
  auto student_sink = std::make_shared<RecordingSink>();
  auto teacher_sink = std::make_shared<RecordingSink>();
  auto student_stream = shared_hub.subscribe("student", topic, student_sink, 0, 0);
  auto teacher_stream = shared_hub.subscribe("teacher", topic, teacher_sink, 0, 2);
  expect(student_stream.has_value() && teacher_stream.has_value(),
         "bridge serves student and teacher viewers of one topic");
  shared_bridge.watch(topic, "sub-1", actor, 1);
  expect(shared_source->after_seqs_[topic] == 1,
         "bridge forwards the first viewer cursor to the source");
  shared_source->emit(JudgeStreamEvent{topic, "run-1", "sub-1", "run-1", 1, "test_finished", 1,
                                       "ok", 1, 1, "", 0.0, 0.0});
  shared_source->emit(JudgeStreamEvent{topic, "run-1", "sub-1", "run-1", 2, "test_finished", 2,
                                       "ok", 1, 1, "", 0.0, 0.0});
  shared_source->emit(JudgeStreamEvent{topic, "run-1", "sub-1", "run-1", 3, "test_finished", 3,
                                       "ok", 1, 1, "", 0.0, 0.0});
  expect(student_sink->frames.size() == 3 && teacher_sink->frames.size() == 1 &&
             contains(teacher_sink->frames.front(), "id: run-1:3"),
         "bridge respects each viewer cursor while sharing one source subscription");

  auto rejoined_sink = std::make_shared<RecordingSink>();
  auto rejoined = shared_hub.subscribe("rejoined", topic, rejoined_sink, 0, 1);
  expect(rejoined.has_value(), "bridge rejoin viewer subscribes");
  shared_bridge.watch(topic, "sub-1", actor, 1);
  expect(shared_source->subscribes == 1 && rejoined_sink->frames.size() == 2,
         "bridge replays recent cached events to a reconnecting viewer");
  shared_hub.unsubscribe(*student_stream);
  shared_hub.unsubscribe(*teacher_stream);
  shared_hub.unsubscribe(*rejoined);
  shared_bridge.tick();
  expect(shared_source->unsubscribes == 1, "bridge tick unsubscribes shared topic");
}

void test_client_ip() {
  using cms::gateway::TrustedProxies;
  const auto ip = [](int a, int b, int c, int d) {
    return std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c) + "." +
           std::to_string(d);
  };
  const std::string loopback = ip(127, 0, 0, 1);
  const std::string private_a = ip(172, 18, 0, 2);
  const std::string private_b = ip(10, 1, 2, 3);
  const std::string private_c = ip(192, 168, 1, 9);
  const std::string public_a = ip(203, 0, 113, 9);
  const std::string public_b = ip(198, 51, 100, 7);
  const std::string public_c = ip(198, 51, 100, 20);
  const std::string forged = ip(192, 0, 2, 10);
  const TrustedProxies defaults = TrustedProxies::defaults();
  expect(defaults.contains(loopback) && defaults.contains("::1") &&
             !defaults.contains(private_a) && !defaults.contains(private_b) &&
             !defaults.contains(private_c) && !defaults.contains("fd00::1"),
         "default trusted proxies cover loopback only");
  expect(!defaults.contains(public_a) && !defaults.contains(public_c) &&
             !defaults.contains("not-an-ip"),
         "default trusted proxies reject public and invalid addresses");
  expect(cms::gateway::resolve_client_ip(public_a, public_b, defaults) == public_a,
         "untrusted peer keeps the peer address");
  expect(cms::gateway::resolve_client_ip(loopback, public_b, defaults) == public_b,
         "trusted loopback peer forwards the client address");
  expect(cms::gateway::resolve_client_ip(public_a, forged, defaults) == public_a,
         "forged X-Forwarded-For from a public peer is ignored");
  expect(cms::gateway::resolve_client_ip(private_a, forged, defaults) == private_a,
         "forged X-Forwarded-For from an untrusted private peer is ignored");
  expect(cms::gateway::resolve_client_ip(loopback, forged + ", " + loopback, defaults) == forged,
         "trusted loopback chain returns the first untrusted client hop");
  expect(cms::gateway::resolve_client_ip(loopback, public_b + ", " + loopback, defaults) ==
             public_b,
         "forwarded chain skips only trusted hops");
  expect(cms::gateway::resolve_client_ip(loopback, "evil.example, " + public_b, defaults) ==
             loopback,
         "malformed forwarded entry falls back to the peer");
  expect(cms::gateway::resolve_client_ip(loopback, loopback, defaults) == loopback,
         "all-trusted forwarded chain uses the leftmost client");
  expect(cms::gateway::resolve_client_ip(loopback, "", defaults) == loopback,
         "absent forwarded header keeps the peer");
  auto custom = TrustedProxies::parse("192.0.2.0/24, 2001:db8::/32");
  expect(custom.has_value() && custom->contains("192.0.2.55") && custom->contains("2001:db8::1") &&
             !custom->contains("203.0.113.1") && !custom->contains("127.0.0.1"),
         "custom trusted proxy ranges are exact");
  expect(custom.has_value() &&
             cms::gateway::resolve_client_ip("192.0.2.10", forged, *custom) == forged,
         "configured proxy CIDR trusts the forwarded client address");
  expect(custom.has_value() &&
             cms::gateway::resolve_client_ip(loopback, forged, *custom) == loopback,
         "configured proxy list replaces the loopback default");
  expect(!TrustedProxies::parse("not-an-ip").has_value() &&
             !TrustedProxies::parse("192.0.2.0/33").has_value(),
         "invalid trusted proxy entries are refused");
  auto empty = TrustedProxies::parse("");
  expect(empty.has_value() && empty->empty() &&
             cms::gateway::resolve_client_ip("127.0.0.1", "198.51.100.7", *empty) == "127.0.0.1",
         "empty trusted proxy list never trusts forwarded headers");
}

void test_worker_pool() {
  cms::gateway::WorkerPool pool(3);
  std::atomic<int> running{0};
  std::atomic<int> peak{0};
  std::atomic<int> finished{0};
  for (int index = 0; index < 6; ++index) {
    expect(pool.submit([&]() {
      const int now = running.fetch_add(1) + 1;
      int previous = peak.load();
      while (previous < now && !peak.compare_exchange_weak(previous, now)) {
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      running.fetch_sub(1);
      finished.fetch_add(1);
    }),
           "worker pool accepts queue entry under capacity");
  }
  for (int attempt = 0; attempt < 100 && finished.load() < 6; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  expect(finished.load() == 6 && pool.size() == 3 && peak.load() >= 2 && peak.load() <= 3,
         "worker pool runs blocking tasks across worker threads");

  cms::gateway::WorkerPool bounded(1, std::chrono::milliseconds(400), 1);
  std::atomic<bool> release{false};
  std::atomic<bool> started{false};
  expect(bounded.submit([&]() {
           started.store(true);
           while (!release.load()) {
             std::this_thread::sleep_for(std::chrono::milliseconds(5));
           }
         }),
         "bounded pool accepts the running task");
  for (int attempt = 0; attempt < 100 && !started.load(); ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  expect(bounded.submit([]() {}), "bounded pool accepts one queued task");
  expect(!bounded.submit([]() {}), "bounded pool refuses work when the queue is full");
  expect(bounded.queued_tasks() == 1 && bounded.queue_capacity() == 1,
         "bounded pool tracks queued work and capacity");
  release.store(true);
}

void test_worker_pool_shutdown() {
  {
    auto token = std::make_shared<cms::gateway::CancelToken>();
    std::atomic<bool> cancelled{false};
    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    std::mutex mutex;
    std::condition_variable cv;
    const auto hook_id = token->add_hook([&]() {
      {
        std::lock_guard<std::mutex> lock(mutex);
        cancelled.store(true);
      }
      cv.notify_all();
    });
    expect(hook_id != 0 && !token->is_cancelled(), "cancel token registers hook");
    const auto queued = std::make_shared<std::atomic<int>>(0);
    cms::gateway::WorkerPool pool(1, std::chrono::milliseconds(400));
    expect(pool.submit(
        [&]() {
          started.store(true);
          std::unique_lock<std::mutex> lock(mutex);
          cv.wait_for(lock, std::chrono::seconds(5), [&]() { return cancelled.load(); });
          finished.store(true);
        },
        token), "pool accepts cancelled task");
    for (int index = 0; index < 3; ++index) {
      expect(pool.submit([queued]() { queued->fetch_add(1); }),
             "pool accepts queued task for shutdown drop");
    }
    for (int attempt = 0; attempt < 100 && !started.load(); ++attempt) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto stop_started = std::chrono::steady_clock::now();
    pool.stop();
    const auto stop_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - stop_started)
                                  .count();
    expect(started.load() && stop_elapsed < 350,
           "pool stop cancels a cooperative in-flight task quickly");
    expect(cancelled.load() && finished.load(), "pool stop runs the cancel hook");
    expect(queued->load() == 0, "pool stop drops queued tasks without executing them");
    expect(pool.stopping(), "pool reports stopping after stop");
    token->remove_hook(hook_id);
  }
  {
    const auto slow = std::make_shared<std::atomic<int>>(0);
    const auto queued = std::make_shared<std::atomic<int>>(0);
    const auto started_at = std::chrono::steady_clock::now();
    {
      cms::gateway::WorkerPool pool(2, std::chrono::milliseconds(100));
      for (int index = 0; index < 2; ++index) {
        expect(pool.submit([slow]() {
          std::this_thread::sleep_for(std::chrono::milliseconds(1200));
          slow->fetch_add(1);
        }), "pool accepts slow task");
      }
      expect(pool.submit([queued]() { queued->fetch_add(1); }),
             "pool accepts queued task before bounded stop");
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started_at)
                             .count();
    expect(elapsed >= 100 && elapsed < 600,
           "pool shutdown is bounded when in-flight tasks ignore cancellation");
    expect(queued->load() == 0 && slow->load() == 0,
           "bounded shutdown drops queued work and detaches slow in-flight tasks");
  }
  {
    auto token = std::make_shared<cms::gateway::CancelToken>();
    token->cancel();
    std::atomic<int> called{0};
    const auto id = token->add_hook([&]() { called.fetch_add(1); });
    expect(id == 0 && called.load() == 1 && token->is_cancelled(),
           "already-cancelled token runs new hooks immediately");
  }
}
void test_messages_and_task_cache() {
  using cms::gateway::TaskMetadataCache;
  using cms::gateway::TaskMetadata;
  expect(cms::gateway::ui::strings("en").task_bank == "Task bank" &&
             cms::gateway::ui::strings("th").task_bank == "คลังโจทย์" &&
             cms::gateway::ui::strings("th-TH").task_bank == "คลังโจทย์" &&
             cms::gateway::ui::strings("fr").task_bank == "Task bank",
         "compiled EN/TH chrome catalog resolves locale tags");
  expect(cms::gateway::ui::verdict_label("ok", "th") == "ผ่าน" &&
             cms::gateway::ui::verdict_label("ok", "en") == "Accepted" &&
             cms::gateway::ui::difficulty_label("hard", "th") == "ยาก",
         "verdict and difficulty labels use the catalog");
  std::map<std::string, std::string> entries;
  TaskMetadataCache cache(
      TaskMetadataCache::Store{
          .get = [&entries](std::string_view ns, std::string_view key) {
            static_cast<void>(ns);
            auto found = entries.find(std::string(key));
            if (found == entries.end()) {
              return cms::Result<std::optional<std::string>>{std::nullopt};
            }
            return cms::Result<std::optional<std::string>>{found->second};
          },
          .put = [&entries](std::string_view ns, std::string_view key, std::string_view value,
                            std::chrono::seconds ttl) {
            static_cast<void>(ns);
            static_cast<void>(ttl);
            entries[std::string(key)] = std::string(value);
            return cms::Result<void>{};
          },
          .invalidate = [&entries](std::string_view ns, std::string_view key) {
            static_cast<void>(ns);
            return cms::Result<bool>{entries.erase(std::string(key)) > 0};
          },
          .invalidate_namespace = [&entries](std::string_view ns) {
            static_cast<void>(ns);
            const std::size_t removed = entries.size();
            entries.clear();
            return cms::Result<std::size_t>{removed};
          },
      });
  expect(!cache.find("two-sum").has_value(), "task cache misses before remember");
  cache.remember("two-sum", TaskMetadata{"task-uuid", 3});
  const auto hit = cache.find("two-sum");
  expect(hit.has_value() && hit->task_id == "task-uuid" && hit->task_version == 3,
         "task cache round-trips immutable task metadata");
  expect(!TaskMetadataCache::decode("bad").has_value() &&
             !TaskMetadataCache::decode("task|0").has_value(),
         "task cache decode rejects malformed values");
  cache.invalidate("two-sum");
  expect(!cache.find("two-sum").has_value(), "task cache invalidates one slug");
  cache.remember("a", TaskMetadata{"a-uuid", 1});
  cache.remember("b", TaskMetadata{"b-uuid", 2});
  cache.invalidate_all();
  expect(!cache.find("a").has_value() && !cache.find("b").has_value(),
         "task cache invalidates the bank.task namespace");
}

int main() {
  test_html_types();
  test_labels_and_url_helpers();
  test_mathml_components();
  test_csp_headers();
  test_json();
  test_sse();
  test_judge_bridge();
  test_client_ip();
  test_worker_pool();
  test_worker_pool_shutdown();
  test_auth_routes();
  test_task_and_submission_routes();
  test_api_routes();
  test_classroom_and_admin_routes();
  test_tokens_and_assets();
  test_messages_and_task_cache();
  if (g_failures != 0) {
    std::cerr << g_failures << " gateway component assertion(s) failed\n";
    return 1;
  }
  std::cout << "gateway component assertions passed\n";
  return 0;
}
