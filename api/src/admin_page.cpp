#include <cms/api/admin_routes.hpp>

#include <array>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

#include <sqlpp23/sqlpp23.h>

#include <cms/db/tables.hpp>
#include <cms/error.hpp>

namespace cms::api {
namespace {

struct PanelWords {
  std::string_view title;
  std::string_view lede;
  std::string_view roster;
  std::string_view empty;
  std::string_view create_learner;
  std::string_view create_admin;
  std::string_view approve;
  std::string_view revoke_admin;
  std::string_view issue_verification;
  std::string_view submit;
  std::string_view id;
  std::string_view handle;
  std::string_view status;
  std::string_view level;
  std::string_view email;
  std::string_view password;
  std::string_view role;
  std::string_view learner_id;
  std::string_view admin_id;
  std::string_view grant_role;
  std::string_view role_name;
};

constexpr PanelWords THAI_PANEL{.title = "แผงผู้ดูแลระบบ",
                                .lede = "ลงชื่อเข้าใช้ในชื่อ",
                                .roster = "ผู้เรียน",
                                .empty = "ยังไม่มีบัญชีผู้เรียน",
                                .create_learner = "สร้างบัญชีผู้เรียน",
                                .create_admin = "สร้างบัญชีผู้ดูแลระบบ",
                                .approve = "อนุมัติผู้เรียน",
                                .revoke_admin = "ถอดสิทธิ์ผู้ดูแลระบบ",
                                .issue_verification = "ออกโทเคนยืนยันอีเมล",
                                .submit = "บันทึก",
                                .id = "รหัส",
                                .handle = "ชื่อผู้ใช้",
                                .status = "สถานะ",
                                .level = "ระดับ",
                                .email = "อีเมล",
                                .password = "รหัสผ่าน",
                                .role = "รหัสบทบาท คั่นด้วยจุลภาค",
                                .learner_id = "รหัสผู้เรียน",
                                .admin_id = "รหัสผู้ดูแลระบบ",
                                .grant_role = "ให้บทบาท",
                                .role_name = "รหัสบทบาท"};

constexpr PanelWords ENGLISH_PANEL{.title = "Administrator panel",
                                   .lede = "Signed in as",
                                   .roster = "Learners",
                                   .empty = "No learner accounts yet",
                                   .create_learner = "Create a learner",
                                   .create_admin = "Create an administrator",
                                   .approve = "Approve a learner",
                                   .revoke_admin = "Revoke an administrator",
                                   .issue_verification = "Issue a verification token",
                                   .submit = "Save",
                                   .id = "Id",
                                   .handle = "Handle",
                                   .status = "Status",
                                   .level = "Level",
                                   .email = "Email",
                                   .password = "Password",
                                   .role = "Role ids, comma separated",
                                   .learner_id = "Learner id",
                                   .admin_id = "Administrator id",
                                   .grant_role = "Grant a role",
                                   .role_name = "Role id"};

/// The canned sentences a completed action shows. Like the sign-in page's notices, no request-supplied
/// text ever becomes page copy.
struct PanelNotice {
  std::string_view code;
  std::string_view english;
  std::string_view thai;
};

constexpr std::array<PanelNotice, 9> NOTICES{{
    {"learner-created", "Created the learner account.", "สร้างบัญชีผู้เรียนแล้ว"},
    {"admin-created", "Created the administrator account.", "สร้างบัญชีผู้ดูแลระบบแล้ว"},
    {"learner-approved", "Approved the learner account.", "อนุมัติบัญชีผู้เรียนแล้ว"},
    {"admin-revoked", "Revoked the administrator account.", "ถอดสิทธิ์บัญชีผู้ดูแลระบบแล้ว"},
    {"account-closed", "Closed the learner account.", "ปิดบัญชีผู้เรียนแล้ว"},
    {"verification-issued", "Issued a verification token.", "ออกโทเคนยืนยันแล้ว"},
    {"role-granted", "Granted the role.", "ให้บทบาทแล้ว"},
    {"task-published", "Published the task.", "เผยแพร่โจทย์แล้ว"},
    {"task-approved", "Approved the generated task.", "อนุมัติโจทย์ที่สร้างแล้ว"},
}};

auto pick(const Locale& locale, std::string_view english, std::string_view thai) -> std::string {
  return label(locale, english, {{"th", thai}});
}

auto notice_sentence(const Locale& locale, std::string_view code) -> std::string {
  for (const auto& notice : NOTICES) {
    if (notice.code == code) {
      return label(locale, notice.english, {{"th", notice.thai}});
    }
  }
  return {};
}

auto fill_words(const Locale& locale, nlohmann::json& data) -> void {
  data["title"] = pick(locale, ENGLISH_PANEL.title, THAI_PANEL.title);
  data["lede"] = pick(locale, ENGLISH_PANEL.lede, THAI_PANEL.lede);
  data["roster_label"] = pick(locale, ENGLISH_PANEL.roster, THAI_PANEL.roster);
  data["empty_label"] = pick(locale, ENGLISH_PANEL.empty, THAI_PANEL.empty);
  data["create_learner_label"] = pick(locale, ENGLISH_PANEL.create_learner, THAI_PANEL.create_learner);
  data["create_admin_label"] = pick(locale, ENGLISH_PANEL.create_admin, THAI_PANEL.create_admin);
  data["approve_label"] = pick(locale, ENGLISH_PANEL.approve, THAI_PANEL.approve);
  data["revoke_admin_label"] = pick(locale, ENGLISH_PANEL.revoke_admin, THAI_PANEL.revoke_admin);
  data["close_account_label"] = pick(locale, "Close a learner account", "ปิดบัญชีผู้เรียน");
  data["publish_task_label"] = pick(locale, "Publish a task", "เผยแพร่โจทย์");
  data["approve_task_label"] = pick(locale, "Approve a generated task", "อนุมัติโจทย์ที่สร้าง");
  data["comparisons_link_label"] = pick(locale, "Comparisons", "ตรวจความคล้าย");
  data["generate_link_label"] = pick(locale, "Generate", "สร้างโจทย์");
  data["models_link_label"] = pick(locale, "Models", "โมเดล");
  data["orgs_link_label"] = pick(locale, "Schools", "โรงเรียน");
  data["issue_verification_label"] =
      pick(locale, ENGLISH_PANEL.issue_verification, THAI_PANEL.issue_verification);
  data["submit_label"] = pick(locale, ENGLISH_PANEL.submit, THAI_PANEL.submit);
  data["id_label"] = pick(locale, ENGLISH_PANEL.id, THAI_PANEL.id);
  data["handle_label"] = pick(locale, ENGLISH_PANEL.handle, THAI_PANEL.handle);
  data["status_label"] = pick(locale, ENGLISH_PANEL.status, THAI_PANEL.status);
  data["level_label"] = pick(locale, ENGLISH_PANEL.level, THAI_PANEL.level);
  data["email_label"] = pick(locale, ENGLISH_PANEL.email, THAI_PANEL.email);
  data["password_label"] = pick(locale, ENGLISH_PANEL.password, THAI_PANEL.password);
  data["role_label"] = pick(locale, ENGLISH_PANEL.role, THAI_PANEL.role);
  data["learner_id_label"] = pick(locale, ENGLISH_PANEL.learner_id, THAI_PANEL.learner_id);
  data["admin_id_label"] = pick(locale, ENGLISH_PANEL.admin_id, THAI_PANEL.admin_id);
  data["grant_role_label"] = pick(locale, ENGLISH_PANEL.grant_role, THAI_PANEL.grant_role);
  data["role_name_label"] = pick(locale, ENGLISH_PANEL.role_name, THAI_PANEL.role_name);
}

}  // namespace

auto read_roles(db::connection& database) -> Result<std::vector<RoleRow>> {
  auto rows = std::vector<RoleRow>{};
  try {
    for (const auto& row : database(sqlpp::select(db::roles.id, db::roles.name)
                                        .from(db::roles)
                                        .order_by(db::roles.name.asc()))) {
      rows.push_back(RoleRow{.id = std::string{row.id}, .name = std::string{row.name}});
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return rows;
}

auto read_administrators(db::connection& database) -> Result<std::vector<AdminRow>> {
  auto rows = std::vector<AdminRow>{};
  try {
    for (const auto& row : database(sqlpp::select(db::adminAccounts.id, db::adminAccounts.handle)
                                        .from(db::adminAccounts)
                                        .order_by(db::adminAccounts.handle.asc()))) {
      rows.push_back(AdminRow{.id = std::string{row.id}, .handle = std::string{row.handle}});
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return rows;
}

auto read_organisations(db::connection& database) -> Result<std::vector<OrganisationRow>> {
  auto rows = std::vector<OrganisationRow>{};
  try {
    for (const auto& row : database(sqlpp::select(db::organisations.id, db::organisations.name)
                                        .from(db::organisations)
                                        .order_by(db::organisations.name.asc()))) {
      rows.push_back(OrganisationRow{.id = std::string{row.id}, .name = std::string{row.name}});
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return rows;
}

auto read_learner_roster(db::connection& database) -> Result<std::vector<LearnerRow>> {
  auto rows = std::vector<LearnerRow>{};
  try {
    for (const auto& row :
         database(sqlpp::select(db::learnerAccounts.id, db::learnerAccounts.handle,
                                db::learnerAccounts.status, db::learnerAccounts.levelId)
                      .from(db::learnerAccounts)
                      .order_by(db::learnerAccounts.handle.asc()))) {
      rows.push_back(LearnerRow{.id = std::string{row.id},
                                .handle = std::string{row.handle},
                                .status = std::string{row.status},
                                .level = row.levelId.has_value() ? std::string{*row.levelId}
                                                                 : std::string{}});
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return rows;
}

auto read_admin_handle(db::connection& database, std::string_view admin_id) -> Result<std::string> {
  try {
    for (const auto& row : database(sqlpp::select(db::adminAccounts.handle)
                                        .from(db::adminAccounts)
                                        .where(db::adminAccounts.id == std::string{admin_id}))) {
      return std::string{row.handle};
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return std::unexpected(Error::make(ErrorCode::not_found,
                                     "the signed-in administrator no longer exists"));
}

auto task_form_model(const Locale& locale, std::string_view site_name, const TaskForm& form,
                     std::string_view site_tagline, std::string_view site_base_url,
                     std::string_view site_contact_email) -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/admin/tasks/new";
  data["has_canonical"] = !site_base_url.empty();
  data["csrf_token"] = form.csrf_token;
  const auto notice = [&form, &locale]() -> std::string {
    if (form.notice == "draft-saved") {
      return pick(locale, "Saved the draft.", "บันทึกฉบับร่างแล้ว");
    }
    return form.notice.empty() ? std::string{}
                               : pick(locale, "The form was refused.", "แบบฟอร์มถูกปฏิเสธ");
  }();
  data["notice"] = notice;
  data["has_notice"] = !notice.empty();
  data["message"] = form.message;
  data["has_message"] = !form.message.empty();
  data["heading"] = pick(locale, "New task draft", "แบบฝึกหัดใหม่");
  data["lede"] = pick(
      locale,
      "The fields below are the ones this task type defines; a field the database does not "
      "define is not on this page.",
      "ช่องด้านล่างคือช่องที่ชนิดแบบฝึกหัดนี้ประกาศไว้ ช่องที่ฐานข้อมูลไม่ได้ประกาศจะไม่ปรากฏ");
  data["types_label"] = pick(locale, "Task type", "ชนิดแบบฝึกหัด");
  data["no_types_label"] = pick(locale, "No task type is defined yet", "ยังไม่มีชนิดแบบฝึกหัด");
  data["no_fields_label"] = pick(locale, "This type declares no field yet", "ชนิดนี้ยังไม่ประกาศช่องใด");
  data["title_en_label"] = pick(locale, "Title (English)", "ชื่อ (อังกฤษ)");
  data["title_th_label"] = pick(locale, "Title (Thai)", "ชื่อ (ไทย)");
  data["difficulty_label"] = pick(locale, "Difficulty", "ระดับความยาก");
  data["submit_label"] = pick(locale, "Save draft", "บันทึกฉบับร่าง");
  data["required_label"] = pick(locale, "required", "จำเป็น");

  data["types"] = nlohmann::json::array();
  for (const auto& type : form.types) {
    data["types"].push_back({{"id", type.id},
                             {"title", pick(locale, type.title_en, type.title_th)},
                             {"is_selected", type.id == form.selected_type}});
  }
  data["has_types"] = !form.types.empty();

  data["has_selected"] = false;
  data["fields"] = nlohmann::json::array();
  for (const auto& type : form.types) {
    if (type.id != form.selected_type) {
      continue;
    }
    data["has_selected"] = true;
    data["selected_id"] = type.id;
    data["selected_title"] = pick(locale, type.title_en, type.title_th);
    for (const auto& field : type.fields) {
      data["fields"].push_back(
          {{"key", field.key},
           {"label", pick(locale, field.label_en, field.label_th)},
           {"kind", field.kind},
           {"is_required", field.is_required},
           {"is_text", field.kind == "text" || field.kind == "file"},
           {"is_choice", field.kind == "choice"},
           {"is_integer", field.kind == "integer"},
           {"is_boolean", field.kind == "boolean"},
           {"hint", field.minimum.has_value() && field.maximum.has_value()
                        ? std::to_string(*field.minimum) + " – " + std::to_string(*field.maximum)
                        : std::string{}},
           {"bound_hint", field.minimum.has_value() && field.maximum.has_value()},
           {"choices", field.choices}});
    }
  }
  data["has_fields"] = !data["fields"].empty();
  return data;
}

auto panel_model(const Locale& locale, std::string_view site_name, const PanelHome& home,
                 std::string_view site_tagline, std::string_view site_base_url,
                 std::string_view site_contact_email) -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/admin";
  data["has_canonical"] = !site_base_url.empty();
  fill_words(locale, data);
  data["admin_handle"] = home.admin_handle;
  data["csrf_token"] = home.csrf_token;
  const auto notice = notice_sentence(locale, home.notice);
  data["notice"] = notice;
  data["has_notice"] = !notice.empty();
  data["message"] = home.message;
  data["has_message"] = !home.message.empty();
  data["learners"] = nlohmann::json::array();
  for (const auto& learner : home.learners) {
    data["learners"].push_back({{"id", learner.id},
                                {"handle", learner.handle},
                                {"status", learner.status},
                                {"level", learner.level}});
  }
  data["has_learners"] = !home.learners.empty();
  data["roles"] = nlohmann::json::array();
  for (const auto& role : home.roles) {
    data["roles"].push_back({{"id", role.id}, {"name", role.name}});
  }
  data["has_roles"] = !home.roles.empty();
  data["administrators"] = nlohmann::json::array();
  for (const auto& administrator : home.administrators) {
    data["administrators"].push_back(
        {{"id", administrator.id}, {"handle", administrator.handle}});
  }
  data["has_administrators"] = !home.administrators.empty();
  return data;
}

auto organisations_model(const Locale& locale, std::string_view site_name,
                         const std::vector<OrganisationRow>& organisations,
                         std::string_view csrf_token, std::string_view site_tagline,
                         std::string_view site_base_url, std::string_view site_contact_email)
    -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/admin/orgs";
  data["has_canonical"] = !site_base_url.empty();
  data["heading"] = label(locale, "Schools", {{"th", "โรงเรียน"}});
  data["lede"] = label(locale, "The schools an administrator added; the signup form offers them.",
                       {{"th", "รายชื่อโรงเรียนที่ผู้ดูแลเพิ่มไว้ ผู้สมัครเลือกจากรายการนี้"}});
  data["list_heading"] = label(locale, "Schools in use", {{"th", "รายชื่อที่ใช้อยู่"}});
  data["empty_label"] = label(locale, "No school in the list yet", {{"th", "ยังไม่มีโรงเรียนในรายการ"}});
  data["name_label"] = label(locale, "School name", {{"th", "ชื่อโรงเรียน"}});
  data["submit_label"] = label(locale, "Add school", {{"th", "เพิ่มโรงเรียน"}});
  data["action"] = std::string{ORGANISATIONS_PATH};
  data["csrf_token"] = std::string{csrf_token};
  data["organisations"] = nlohmann::json::array();
  for (const auto& organisation : organisations) {
    data["organisations"].push_back({{"id", organisation.id}, {"name", organisation.name}});
  }
  data["has_organisations"] = !organisations.empty();
  return data;
}

auto comparisons_model(const Locale& locale, std::string_view site_name, const ComparisonPage& page,
                       std::string_view site_tagline, std::string_view site_base_url,
                       std::string_view site_contact_email) -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/admin/comparisons";
  data["has_canonical"] = !site_base_url.empty();
  data["heading"] = pick(locale, "Comparisons", "ตรวจความคล้ายของคำตอบ");
  data["lede"] = pick(
      locale,
      "Submission pairs measured by shared token windows for one classroom and task version.",
      "คู่คำตอบที่วัดจากหน้าต่างโทเคนในห้องเรียนและรุ่นโจทย์ที่เลือก");
  data["classroom_label"] = pick(locale, "Classroom id", "รหัสห้องเรียน");
  data["task_label"] = pick(locale, "Task id", "รหัสโจทย์");
  data["version_label"] = pick(locale, "Version", "เวอร์ชัน");
  data["query_submit_label"] = pick(locale, "Load pairs", "อ่านรายการ");
  data["pairs_heading"] = pick(locale, "Measured pairs", "คู่ที่วัดได้");
  data["detail_heading"] = pick(locale, "Selected pair", "รายละเอียดคู่ที่เลือก");
  data["left_label"] = pick(locale, "Left submission", "คำตอบซ้าย");
  data["right_label"] = pick(locale, "Right submission", "คำตอบขวา");
  data["window_label"] = pick(locale, "Window", "หน้าต่าง");
  data["shared_label"] = pick(locale, "Shared", "โทเคนร่วม");
  data["smaller_label"] = pick(locale, "Smaller", "ขนาดเล็กกว่า");
  data["ratio_label"] = pick(locale, "Share", "สัดส่วน");
  data["meter_label"] = pick(locale, "Overlap", "มาตรความคล้าย");
  data["empty_label"] = pick(locale, "No measured pairs for this classroom and task version yet.",
                             "ยังไม่มีคู่ที่วัดได้สำหรับเงื่อนไขนี้");
  data["prompt_label"] = pick(locale,
                              "Enter a classroom id, task id, and version to load measured pairs.",
                              "ระบุรหัสห้องเรียน รหัสโจทย์ และเวอร์ชันเพื่ออ่านรายการ");
  data["detail_empty_label"] = pick(locale, "Select a row to inspect its exact counters.",
                                    "เลือกหนึ่งแถวเพื่อดูตัวเลขเทียบกัน");
  data["classroom"] = page.classroom;
  data["task"] = page.task;
  data["version"] = page.version;
  data["has_query"] = page.has_query;
  data["has_error"] = !page.error_message.empty();
  data["error_message"] = page.error_message;
  data["action"] = std::string{COMPARISONS_PATH};
  data["pairs"] = nlohmann::json::array();
  auto selected = nlohmann::json{{"left", ""}, {"right", ""}, {"window", 0}, {"shared", 0},
                                 {"smaller", 0}, {"ratio_label", "0%"}};
  for (std::size_t index = 0; index < page.pairs.size(); ++index) {
    const auto& row = page.pairs[index];
    const auto ratio = row.smaller > 0 ? static_cast<int>((row.shared * 100) / row.smaller) : 0;
    const auto ratio_label = std::to_string(ratio) + "%";
    const auto entry = nlohmann::json{{"left", row.left_submission},
                                      {"right", row.right_submission},
                                      {"window", row.token_window},
                                      {"shared", row.shared},
                                      {"smaller", row.smaller},
                                      {"ratio", ratio},
                                      {"ratio_label", ratio_label}};
    if (index == 0) {
      selected = entry;
    }
    data["pairs"].push_back(entry);
  }
  data["has_pairs"] = !page.pairs.empty();
  data["selected"] = selected;
  return data;
}

auto publish_model(const Locale& locale, std::string_view site_name, const PanelActionForm& form,
                   std::string_view site_tagline, std::string_view site_base_url,
                   std::string_view site_contact_email) -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/admin/publish";
  data["has_canonical"] = !site_base_url.empty();
  data["heading"] = pick(locale, "Publish a task", "เผยแพร่โจทย์");
  data["lede"] = pick(locale, "Move a certified generation job into the task version it belongs to.",
                      "ย้ายผลลัพธ์จากงานสร้างที่ผ่านการรับรองแล้วเข้าสู่โจทย์รุ่นที่ระบุ");
  data["facts_heading"] = pick(locale, "Preconditions", "เงื่อนไขก่อนเผยแพร่");
  data["form_heading"] = pick(locale, "Release target", "ข้อมูลที่จะเผยแพร่");
  data["capability_label"] = pick(locale, "Required capability", "สิทธิ์ที่ต้องมี");
  data["capability_value"] = "content:publish";
  data["effect_label"] = pick(locale, "Effect", "ผลของคำสั่ง");
  data["effect_value"] = pick(
      locale, "Publishes the task version from the chosen generation job and records an audit row.",
      "บันทึกสถานะโจทย์เป็น published จากงานสร้างที่เลือก และลงบันทึกตรวจสอบ");
  data["task_id_label"] = pick(locale, "Task id", "รหัสโจทย์");
  data["task_version_label"] = pick(locale, "Version", "เวอร์ชัน");
  data["job_id_label"] = pick(locale, "Job id", "รหัสงาน");
  data["submit_label"] = pick(locale, "Publish task", "เผยแพร่โจทย์");
  const auto notice = notice_sentence(locale, form.notice);
  data["notice"] = notice;
  data["has_notice"] = !notice.empty();
  data["message"] = form.message;
  data["has_message"] = !form.message.empty();
  data["action"] = std::string{PUBLISH_PATH};
  data["csrf_token"] = form.csrf_token;
  data["back_href"] = "/admin/generate";
  data["back_label"] = pick(locale, "Back to generation jobs", "กลับไปหน้าสร้างโจทย์");
  data["approve_href"] = std::string{APPROVE_TASK_PATH};
  data["approve_label"] = pick(locale, "Approve a generated task", "อนุมัติโจทย์ที่สร้าง");
  return data;
}

auto approve_task_model(const Locale& locale, std::string_view site_name,
                        const PanelActionForm& form, std::string_view site_tagline,
                        std::string_view site_base_url, std::string_view site_contact_email)
    -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/admin/approve-task";
  data["has_canonical"] = !site_base_url.empty();
  data["heading"] = pick(locale, "Approve a generated task", "อนุมัติโจทย์ที่สร้าง");
  data["lede"] = pick(locale, "Record an administrator approval for a generated task before publishing.",
                      "บันทึกการอนุมัติสำหรับโจทย์ที่สร้างด้วยระบบก่อนเปิดเผยแพร่");
  data["facts_heading"] = pick(locale, "Approval rule", "เงื่อนไขการอนุมัติ");
  data["form_heading"] = pick(locale, "Task target", "โจทย์ที่จะอนุมัติ");
  data["capability_label"] = pick(locale, "Required capability", "สิทธิ์ที่ต้องมี");
  data["capability_value"] = "user:approve";
  data["effect_label"] = pick(locale, "Effect", "ผลของคำสั่ง");
  data["effect_value"] = pick(
      locale,
      "Writes the approver and timestamp on the origin = ai task row and records an audit row.",
      "บันทึกผู้อนุมัติและเวลาลงในแถวของโจทย์ origin = ai และลงบันทึกตรวจสอบ");
  data["task_id_label"] = pick(locale, "Task id", "รหัสโจทย์");
  data["task_version_label"] = pick(locale, "Version", "เวอร์ชัน");
  data["submit_label"] = pick(locale, "Approve task", "อนุมัติโจทย์");
  const auto notice = notice_sentence(locale, form.notice);
  data["notice"] = notice;
  data["has_notice"] = !notice.empty();
  data["message"] = form.message;
  data["has_message"] = !form.message.empty();
  data["action"] = std::string{APPROVE_TASK_PATH};
  data["csrf_token"] = form.csrf_token;
  data["publish_href"] = std::string{PUBLISH_PATH};
  data["publish_label"] = pick(locale, "Go to publish", "ไปหน้าเผยแพร่โจทย์");
  return data;
}

auto close_account_model(const Locale& locale, std::string_view site_name,
                         const PanelActionForm& form, std::string_view site_tagline,
                         std::string_view site_base_url, std::string_view site_contact_email)
    -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/admin/close-account";
  data["has_canonical"] = !site_base_url.empty();
  data["heading"] = pick(locale, "Close a learner account", "ปิดบัญชีผู้เรียน");
  data["lede"] = pick(locale, "This action cannot be undone. Verify the learner id before confirming.",
                      "คำสั่งนี้ไม่สามารถย้อนกลับได้ กรุณาตรวจสอบรหัสผู้เรียนก่อนกดยืนยัน");
  data["consequence_heading"] = pick(locale, "Consequence", "ผลที่ตามมา");
  data["consequence_body"] = pick(
      locale,
      "The handle becomes a closed tombstone and the email, verification time, password hash, and "
      "level are cleared. Submissions stay attached to the account.",
      "ชื่อผู้ใช้จะถูกเปลี่ยนเป็นรหัสปิดบัญชี อีเมล เวลาที่ยืนยัน รหัสผ่าน และระดับจะถูกลบ "
      "ส่วนรายการส่งคำตอบจะยังอยู่ติดกับบัญชี");
  data["capability_label"] = pick(locale, "Required capability", "สิทธิ์ที่ต้องมี");
  data["capability_value"] = "user:write";
  data["learner_id_label"] = pick(locale, "Learner id", "รหัสผู้เรียน");
  data["submit_label"] = pick(locale, "Close account", "ปิดบัญชีถาวร");
  data["back_href"] = "/admin";
  data["back_label"] = pick(locale, "Back to panel", "กลับไปหน้าแผงผู้ดูแล");
  const auto notice = notice_sentence(locale, form.notice);
  data["notice"] = notice;
  data["has_notice"] = !notice.empty();
  data["message"] = form.message;
  data["has_message"] = !form.message.empty();
  data["action"] = std::string{CLOSE_ACCOUNT_PATH};
  data["csrf_token"] = form.csrf_token;
  return data;
}

}  // namespace cms::api
