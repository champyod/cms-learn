#include <cms/api/auth_view.hpp>

#include <string>
#include <string_view>

namespace cms::api {
namespace {

struct SigninWords {
  std::string_view title;
  std::string_view lede;
  std::string_view email_label;
  std::string_view password_label;
  std::string_view submit_label;
  std::string_view signup_label;
};

constexpr SigninWords THAI_SIGNIN{.title = "เข้าสู่ระบบ",
                                  .lede = "ใช้บัญชีที่ยืนยันอีเมลแล้วเพื่อเข้าสู่ระบบ",
                                  .email_label = "อีเมล",
                                  .password_label = "รหัสผ่าน",
                                  .submit_label = "เข้าสู่ระบบ",
                                  .signup_label = "ยังไม่มีบัญชี? สมัครสมาชิก"};

constexpr SigninWords ENGLISH_SIGNIN{.title = "Sign in",
                                     .lede = "Use an account whose email is verified.",
                                     .email_label = "Email",
                                     .password_label = "Password",
                                     .submit_label = "Sign in",
                                     .signup_label = "No account? Sign up"};

struct SignupWords {
  std::string_view title;
  std::string_view lede;
  std::string_view email_label;
  std::string_view handle_label;
  std::string_view password_label;
  std::string_view submit_label;
  std::string_view signin_label;
};

constexpr SignupWords THAI_SIGNUP{.title = "สมัครสมาชิก",
                                  .lede = "สร้างบัญชี แล้วยืนยันอีเมลของคุณก่อนเข้าสู่ระบบ",
                                  .email_label = "อีเมล",
                                  .handle_label = "ชื่อผู้ใช้",
                                  .password_label = "รหัสผ่าน",
                                  .submit_label = "สมัครสมาชิก",
                                  .signin_label = "มีบัญชีอยู่แล้ว? เข้าสู่ระบบ"};

constexpr SignupWords ENGLISH_SIGNUP{.title = "Sign up",
                                     .lede = "Create an account, then verify your email before signing in.",
                                     .email_label = "Email",
                                     .handle_label = "Handle",
                                     .password_label = "Password",
                                     .submit_label = "Sign up",
                                     .signin_label = "Already have an account? Sign in"};

}  // namespace

auto signin_notice(const Locale& locale, SigninNotice notice) -> std::string {
  switch (notice) {
    case SigninNotice::registered:
      return label(locale,
                   "Your account was created. Open the link we sent to verify your address.",
                   {{"th", "สร้างบัญชีแล้ว เปิดลิงก์ที่เราส่งไปเพื่อยืนยันอีเมล"}});
    case SigninNotice::verified:
      return label(locale, "Your address is verified. Sign in.",
                   {{"th", "ยืนยันอีเมลแล้ว เข้าสู่ระบบได้"}});
    case SigninNotice::approval_pending:
      return label(locale,
                   "Your address is verified. An operator must approve the account before you can sign in.",
                   {{"th", "ยืนยันอีเมลแล้ว ผู้ดูแลต้องอนุมัติบัญชีก่อนจึงจะเข้าสู่ระบบได้"}});
    case SigninNotice::none:
      return {};
  }
  return {};
}

auto signin_model(const Locale& locale, std::string_view site_name, std::string_view message,
                  std::string_view site_tagline, std::string_view site_base_url,
                  std::string_view site_contact_email) -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/signin";
  data["has_canonical"] = !site_base_url.empty();
  data["title"] = label(locale, ENGLISH_SIGNIN.title, {{"th", THAI_SIGNIN.title}});
  data["lede"] = label(locale, ENGLISH_SIGNIN.lede, {{"th", THAI_SIGNIN.lede}});
  data["email_label"] = label(locale, ENGLISH_SIGNIN.email_label, {{"th", THAI_SIGNIN.email_label}});
  data["email_placeholder"] = "you@example.com";
  data["password_label"] =
      label(locale, ENGLISH_SIGNIN.password_label, {{"th", THAI_SIGNIN.password_label}});
  data["submit_label"] = label(locale, ENGLISH_SIGNIN.submit_label, {{"th", THAI_SIGNIN.submit_label}});
  data["signup_label"] = label(locale, ENGLISH_SIGNIN.signup_label, {{"th", THAI_SIGNIN.signup_label}});
  data["signup_href"] = "/signup";
  data["action"] = "/signin";
  data["message"] = std::string{message};
  return data;
}

auto signup_model(const Locale& locale, std::string_view site_name, std::string_view message,
                  std::string_view site_tagline, std::string_view site_base_url,
                  std::string_view site_contact_email) -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/signup";
  data["has_canonical"] = !site_base_url.empty();
  data["title"] = label(locale, ENGLISH_SIGNUP.title, {{"th", THAI_SIGNUP.title}});
  data["lede"] = label(locale, ENGLISH_SIGNUP.lede, {{"th", THAI_SIGNUP.lede}});
  data["email_label"] = label(locale, ENGLISH_SIGNUP.email_label, {{"th", THAI_SIGNUP.email_label}});
  data["email_placeholder"] = "you@example.com";
  data["handle_label"] = label(locale, ENGLISH_SIGNUP.handle_label, {{"th", THAI_SIGNUP.handle_label}});
  data["password_label"] =
      label(locale, ENGLISH_SIGNUP.password_label, {{"th", THAI_SIGNUP.password_label}});
  data["submit_label"] = label(locale, ENGLISH_SIGNUP.submit_label, {{"th", THAI_SIGNUP.submit_label}});
  data["signin_label"] = label(locale, ENGLISH_SIGNUP.signin_label, {{"th", THAI_SIGNUP.signin_label}});
  data["signin_href"] = "/signin";
  data["action"] = "/signup";
  data["message"] = std::string{message};
  return data;
}

auto verify_model(const Locale& locale, std::string_view site_name, VerifyState state,
                  std::string_view message, std::string_view site_tagline,
                  std::string_view site_base_url, std::string_view site_contact_email)
    -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/verify";
  data["has_canonical"] = !site_base_url.empty();
  data["heading"] = label(locale, "Email verification", {{"th", "การยืนยันอีเมล"}});
  data["is_ok"] = state == VerifyState::ok;
  data["is_pending"] = state == VerifyState::pending;
  data["is_error"] = state == VerifyState::error;
  if (state == VerifyState::ok) {
    data["state_label"] = label(locale, "verified", {{"th", "ยืนยันแล้ว"}});
    data["message"] =
        message.empty()
            ? label(locale, "Your email address is verified. You can sign in now.",
                    {{"th", "อีเมลของคุณได้รับการยืนยันแล้ว สามารถเข้าสู่ระบบได้ทันที"}})
            : std::string{message};
    data["primary_href"] = "/signin?verified=active";
  } else if (state == VerifyState::pending) {
    data["state_label"] = label(locale, "pending approval", {{"th", "รออนุมัติ"}});
    data["message"] =
        message.empty()
            ? label(locale,
                    "Your email address is verified. An operator must approve your account before "
                    "you can sign in.",
                    {{"th", "อีเมลของคุณได้รับการยืนยันแล้ว ผู้ดูแลต้องอนุมัติบัญชีก่อนจึงจะเข้าสู่ระบบได้"}})
            : std::string{message};
    data["primary_href"] = "/signin?verified=pending";
  } else {
    data["state_label"] = label(locale, "refused", {{"th", "ไม่สำเร็จ"}});
    data["message"] =
        message.empty()
            ? label(locale, "The verification link is missing or invalid.",
                    {{"th", "ลิงก์ยืนยันอีเมลไม่ครบหรือไม่ถูกต้อง"}})
            : std::string{message};
    data["primary_href"] = "/signin";
  }
  data["primary_label"] = label(locale, "Continue to sign in", {{"th", "ไปหน้าเข้าสู่ระบบ"}});
  data["secondary_href"] = "/signup";
  data["secondary_label"] = label(locale, "Back to sign up", {{"th", "กลับไปหน้าสมัครสมาชิก"}});
  return data;
}

}  // namespace cms::api
