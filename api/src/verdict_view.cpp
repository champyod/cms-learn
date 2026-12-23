#include <cms/api/verdict_view.hpp>

#include <string>
#include <string_view>

namespace cms::api {
namespace {

constexpr std::string_view PENDING_FRAGMENT =
    R"(<section class="mt-8" id="verdict"><p class="opacity-70">{{ verdict_pending }}</p>)"
    R"(<div class="mt-2 grid gap-2" aria-hidden="true">)"
    R"(<div class="skeleton h-3 w-32"></div><div class="skeleton h-3 w-48"></div>)"
    R"(<div class="skeleton h-3 w-40"></div></div></section>)";
constexpr std::string_view FINISHED_FRAGMENT =
    R"(<section class="mt-8" id="verdict"><p class="opacity-70">{{ verdict_label }}</p>{% if has_detail %}<pre class="mt-2 whitespace-pre-wrap rounded border border-base-300 bg-base-200 p-3 text-sm">{{ detail }}</pre>{% endif %}</section>)";

/// The stored verdict is a closed enum; an unrecognised value is reported as judged rather than echoed.
auto verdict_label(const Locale& locale, std::string_view verdict) -> std::string {
  if (verdict == "ok") {
    return label(locale, "Accepted", {{"th", "ผ่าน"}});
  }
  if (verdict == "wrong_answer") {
    return label(locale, "Wrong answer", {{"th", "คำตอบไม่ถูก"}});
  }
  if (verdict == "wrong_format") {
    return label(locale, "Wrong output format", {{"th", "รูปแบบผลลัพธ์ไม่ถูก"}});
  }
  if (verdict == "partially_correct") {
    return label(locale, "Partially correct", {{"th", "ถูกบางส่วน"}});
  }
  if (verdict == "failed") {
    return label(locale, "Failed", {{"th", "ไม่ผ่าน"}});
  }
  if (verdict == "check_failed") {
    return label(locale, "Checker failed", {{"th", "ตัวตรวจสอบล้มเหลว"}});
  }
  return label(locale, "Judged", {{"th", "ตรวจแล้ว"}});
}

}  // namespace

auto verdict_fragment_model(const Locale& locale, const VerdictView& view) -> nlohmann::json {
  auto data = nlohmann::json{};
  data["verdict_pending"] = verdict_pending_label(locale);
  data["verdict_label"] = verdict_label(locale, view.verdict);
  data["detail"] = view.detail;
  data["has_detail"] = !view.detail.empty();
  return data;
}

auto verdict_fragment_source(bool is_pending) -> std::string_view {
  return is_pending ? PENDING_FRAGMENT : FINISHED_FRAGMENT;
}

}  // namespace cms::api
