#include <cms/api/verdict_view.hpp>
#include <cms/api/web.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace {

auto contains(const std::string& haystack, std::string_view needle) -> bool {
  return haystack.find(needle) != std::string::npos;
}

auto render(const cms::api::Locale& locale, const cms::api::VerdictView& view)
    -> cms::Result<std::string> {
  return cms::api::render_fragment(cms::api::verdict_fragment_source(view.is_pending),
                                   cms::api::verdict_fragment_model(locale, view));
}

}  // namespace

TEST_CASE("the pending verdict fragment carries no interval", "[web][unit]") {
  const auto fragment = render(cms::api::choose_locale("th", ""), cms::api::VerdictView{});
  REQUIRE(fragment.has_value());
  CHECK(contains(*fragment, "<section class=\"mt-8\" id=\"verdict\""));
  CHECK_FALSE(contains(*fragment, "hx-get"));
  CHECK_FALSE(contains(*fragment, "hx-trigger"));
  CHECK_FALSE(contains(*fragment, "every 2s"));
  CHECK(contains(*fragment, "ยังไม่มีผลการตรวจ"));
}

TEST_CASE("the finished verdict fragment shows the verdict", "[web][unit]") {
  const auto fragment = render(cms::api::choose_locale("en", ""),
                               cms::api::VerdictView{.is_pending = false, .verdict = "ok"});
  REQUIRE(fragment.has_value());
  CHECK(contains(*fragment, "<section class=\"mt-8\" id=\"verdict\""));
  CHECK(contains(*fragment, "Accepted"));
  CHECK_FALSE(contains(*fragment, "hx-get"));
}

TEST_CASE("an unrecognised stored verdict is reported as judged, never echoed", "[web][unit]") {
  const auto fragment = render(cms::api::choose_locale("en", ""),
                               cms::api::VerdictView{.is_pending = false, .verdict = "<script>"});
  REQUIRE(fragment.has_value());
  CHECK(contains(*fragment, "Judged"));
  CHECK_FALSE(contains(*fragment, "<script>"));
}

TEST_CASE("a finished verdict shows the detail the judge recorded", "[web][unit]") {
  const auto fragment = render(
      cms::api::choose_locale("en", ""),
      cms::api::VerdictView{.is_pending = false,
                            .verdict = "wrong_answer",
                            .detail = "wrong_answer: case 2 (31 ms)\ninput: 4 7\nexpected: 11\nactual: 12"});
  REQUIRE(fragment.has_value());
  CHECK(contains(*fragment, "Wrong answer"));
  CHECK(contains(*fragment, "case 2 (31 ms)"));
  CHECK(contains(*fragment, "expected: 11"));
  CHECK(contains(*fragment, "<pre"));
}

TEST_CASE("a finished verdict with no detail draws no detail block", "[web][unit]") {
  const auto fragment = render(cms::api::choose_locale("en", ""),
                               cms::api::VerdictView{.is_pending = false, .verdict = "ok"});
  REQUIRE(fragment.has_value());
  CHECK(contains(*fragment, "Accepted"));
  CHECK_FALSE(contains(*fragment, "<pre"));
}

TEST_CASE("a detail cannot carry markup into the page", "[web][unit]") {
  const auto fragment = render(
      cms::api::choose_locale("en", ""),
      cms::api::VerdictView{.is_pending = false,
                            .verdict = "wrong_answer",
                            .detail = "wrong_answer: case 1\nactual: <script>alert(1)</script>"});
  REQUIRE(fragment.has_value());
  CHECK(contains(*fragment, "&lt;script&gt;"));
  CHECK_FALSE(contains(*fragment, "<script>alert"));
}


