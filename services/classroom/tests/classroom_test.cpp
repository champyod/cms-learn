#include <cms/classroom/gradebook_timer.hpp>
#include <cms/classroom/lms_store.hpp>
#include <cms/classroom/similarity_engine.hpp>
#include <cms/classroom/event_mesh.hpp>

#include <cstdlib>
#include <chrono>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

auto make_admin(std::string_view id, std::string_view org_id) -> cms::authz::ActorContext {
  cms::authz::ActorContext actor;
  actor.principal_id = std::string{id};
  actor.kind = cms::authz::ActorKind::admin;
  actor.effective_caps.grant(cms::authz::Capability::classroom_read);
  actor.effective_caps.grant(cms::authz::Capability::classroom_manage);
  actor.effective_caps.grant(cms::authz::Capability::similarity_review);
  if (!org_id.empty()) {
    actor.org_memberships.emplace_back(org_id);
  }
  return actor;
}

auto make_learner(std::string_view id, std::string_view classroom_id) -> cms::authz::ActorContext {
  cms::authz::ActorContext actor;
  actor.principal_id = std::string{id};
  actor.kind = cms::authz::ActorKind::learner;
  actor.effective_caps.grant(cms::authz::Capability::classroom_read);
  if (!classroom_id.empty()) {
    actor.classroom_memberships.emplace_back(classroom_id);
  }
  return actor;
}

auto make_service(std::string_view id, std::string_view name) -> cms::authz::ActorContext {
  cms::authz::ActorContext actor;
  actor.principal_id = std::string{id};
  actor.kind = cms::authz::ActorKind::service;
  actor.service_name = std::string{name};
  actor.effective_caps.grant(cms::authz::Capability::classroom_read);
  actor.effective_caps.grant(cms::authz::Capability::submission_grade);
  actor.effective_caps.grant(cms::authz::Capability::similarity_review);
  return actor;
}

auto make_erasure_service(std::string_view id) -> cms::authz::ActorContext {
  cms::authz::ActorContext actor;
  actor.principal_id = std::string{id};
  actor.kind = cms::authz::ActorKind::service;
  actor.service_name = "auth";
  actor.effective_caps.grant(cms::authz::Capability::user_write);
  return actor;
}

void test_event_mesh_contract() {
  const auto domain = cms::classroom::classroom_domain_consumer_options();
  expect(domain.stream == "CMS_DOMAIN_EVENTS" &&
             domain.durable == "domain-event-classroom" &&
             domain.filter_subject == "cms.domain.>" &&
             domain.dlq_subject == "cms.dlq.domain.events" && domain.max_deliver == 10 &&
             domain.ack_wait_ns == 30'000'000'000LL,
         "classroom domain consumer uses ADR 0088 durable and retry options");
  const auto control = cms::classroom::classroom_control_consumer_options("node-1");
  expect(control.stream == "CMS_CONTROL_EVENTS" &&
             control.durable == "service-config-watcher-classroom-node-1" &&
             control.filter_subject == "cms.control.>",
         "classroom control watcher uses per-instance durable name");
  expect(cms::classroom::CLASSROOM_DOMAIN_DURABLE == "domain-event-classroom" &&
             cms::classroom::CLASSROOM_CONFIG_WATCHER_PREFIX ==
                 "service-config-watcher-classroom-",
         "classroom durable constants match ADR 0088");
}

void test_csv_caps_and_formula_neutralization() {
  const std::string oversize(cms::classroom::MAX_ROSTER_CSV_BYTES + 1, 'a');
  const auto oversize_res = cms::classroom::parse_roster_csv(oversize);
  expect(!oversize_res.has_value() &&
             oversize_res.error().code == cms::ErrorCode::invalid_argument,
         "roster CSV over 2 MiB rejected");

  std::string too_many_rows = "principal_id,role\r\n";
  for (std::size_t i = 0; i < cms::classroom::MAX_ROSTER_ROWS + 1; ++i) {
    too_many_rows.append("01950000-0000-7000-8000-000000000001,learner\r\n");
  }
  const auto row_cap_res = cms::classroom::parse_roster_csv(too_many_rows);
  expect(!row_cap_res.has_value() &&
             row_cap_res.error().code == cms::ErrorCode::invalid_argument,
         "roster CSV over 5,000 rows rejected");

  const std::string rfc4180 =
      "principal_id,role\r\n"
      "\"01950000-0000-7000-8000-000000000001\",\"learner\"\r\n"
      "not-a-uuid,teacher\r\n"
      "01950000-0000-7000-8000-000000000002,badrole\r\n";
  const auto parsed = cms::classroom::parse_roster_csv(rfc4180);
  expect(parsed.has_value(), "RFC 4180 roster parsed");
  if (parsed.has_value()) {
    expect(parsed->processed_rows == 3, "processed_rows counts all data rows");
    expect(parsed->rows.size() == 1, "one valid roster row accepted");
    expect(parsed->has_errors && parsed->row_errors.size() == 2,
         "two per-row errors reported");
  }
  const std::string profiled =
      "principal_id,role,display_name,is_external\r\n"
      "\"01950000-0000-7000-8000-000000000001\",learner,Ada Lovelace,true\r\n";
  const auto profiled_rows = cms::classroom::parse_roster_csv(profiled);
  expect(profiled_rows.has_value() && profiled_rows->rows.size() == 1 &&
             profiled_rows->rows[0].display_name == "Ada Lovelace" &&
             profiled_rows->rows[0].is_external,
         "roster CSV accepts display_name and is_external columns");

  expect(cms::classroom::neutralize_csv_cell("=SUM(A1:A2)") == "'=SUM(A1:A2)",
         "neutralize leading =");
  expect(cms::classroom::neutralize_csv_cell("+1+1") == "'+1+1", "neutralize leading +");
  expect(cms::classroom::neutralize_csv_cell("-2+3") == "'-2+3", "neutralize leading -");
  expect(cms::classroom::neutralize_csv_cell("@cmd") == "'@cmd", "neutralize leading @");
  expect(cms::classroom::neutralize_csv_cell("\t=1") == "'\t=1", "neutralize leading tab");
  expect(cms::classroom::neutralize_csv_cell("\r=1") == "'\r=1", "neutralize leading CR");
  expect(cms::classroom::neutralize_csv_cell("   =cmd") == "'   =cmd",
         "neutralize leading spaces before =");
  expect(cms::classroom::neutralize_csv_cell("  @foo") == "'  @foo",
         "neutralize leading spaces before @");
  expect(cms::classroom::neutralize_csv_cell("plain,value") == "plain,value",
         "neutralize leaves safe text untouched");
  expect(cms::classroom::format_csv_cell("  =1,\"2\"") == "\"'  =1,\"\"2\"\"\"",
         "format_csv_cell neutralizes before quoting");
}

void test_announcement_sanitizer() {
  const std::string dirty =
      "<p style=\"color:red\" onclick=\"evil()\">Hello</p>"
      "<script>alert(1)</script>"
      "<style>body{display:none}</style>"
      "<iframe src=\"https://evil.example\"></iframe>"
      "<object data=\"x\"></object>"
      "<embed src=\"y\">"
      "<svg onload=\"alert(2)\"><circle/></svg>"
      "<a href=\"javascript:alert(3)\" style=\"x\">bad</a>"
      "<a href=\"java&#x09;script:alert(4)\">obfuscated</a>"
      "<a href=\"https://example.edu/rules\" onclick=\"bad()\">rules</a>";
  const std::string clean = cms::classroom::sanitize_html(dirty);
  expect(clean.find("<script") == std::string::npos, "script tag removed");
  expect(clean.find("alert(1)") == std::string::npos, "script content removed");
  expect(clean.find("<style") == std::string::npos, "style tag removed");
  expect(clean.find("display:none") == std::string::npos, "style content removed");
  expect(clean.find("<iframe") == std::string::npos, "iframe removed");
  expect(clean.find("<object") == std::string::npos, "object removed");
  expect(clean.find("<embed") == std::string::npos, "embed removed");
  expect(clean.find("<svg") == std::string::npos, "svg removed");
  expect(clean.find("style=") == std::string::npos, "inline style attribute removed");
  expect(clean.find("onclick") == std::string::npos, "onclick attribute removed");
  expect(clean.find("javascript:") == std::string::npos, "javascript URL removed");
  expect(clean.find("href=\"https://example.edu/rules\"") != std::string::npos,
         "safe https link preserved");
  expect(clean.find("rel=\"noopener noreferrer\"") != std::string::npos,
         "safe link gains noopener noreferrer");
  const std::string href_probe = cms::classroom::sanitize_html(
      "<a href=\"/\\evil.example\">x</a><a href=\"//evil.example/y\">y</a>"
      "<a href=\"https:\\evil.example\">z</a><a href=\"/docs/run\">ok</a>");
  expect(href_probe.find("evil.example") == std::string::npos,
         "backslash and protocol-relative href bypasses rejected");
  expect(href_probe.find("href=\"/docs/run\"") != std::string::npos,
         "approved relative href remains");

  const std::string md = cms::classroom::render_announcement_html(
      "# Welcome\n\n- Read [guide](https://example.edu)\n- Skip [bad](javascript:x)\n"
      "<script>boom()</script>\n");
  expect(md.find("<h1>Welcome</h1>") != std::string::npos, "markdown heading rendered");
  expect(md.find("boom()") == std::string::npos, "markdown raw script stripped");
  expect(md.find("javascript:") == std::string::npos, "markdown javascript link stripped");
}

void test_timer_and_late_policy() {
  constexpr std::int64_t t0 = 1'700'000'000 * cms::classroom::MICROS_PER_SECOND;
  constexpr std::int64_t hour = 3600 * cms::classroom::MICROS_PER_SECOND;

  cms::classroom::SubmissionPolicy olympiad;
  olympiad.open_at_us = t0;
  olympiad.has_olympiad_window = true;
  olympiad.timer_ends_at_us = t0 + 5 * hour;
  olympiad.late_policy = cms::classroom::LatePolicy::allow_full;

  const auto early = cms::classroom::evaluate_submission(olympiad, t0 - 1, 100.0);
  expect(!early.has_value() && early.error().code == cms::ErrorCode::conflict,
         "submission before open_at refused");

  const auto nan_score =
      cms::classroom::evaluate_submission(olympiad, t0 + hour, std::numeric_limits<double>::quiet_NaN());
  expect(!nan_score.has_value() && nan_score.error().code == cms::ErrorCode::invalid_argument,
         "NaN score rejected");

  const auto in_win = cms::classroom::evaluate_submission(olympiad, t0 + 4 * hour, 70.0);
  expect(in_win.has_value() && in_win->phase == cms::classroom::SubmissionPhase::in_window &&
             !in_win->is_late && in_win->adjusted_score == 70.0,
         "olympiad in-window submission scored full");

  const auto upsolve = cms::classroom::evaluate_submission(olympiad, t0 + 6 * hour, 100.0);
  expect(upsolve.has_value() && upsolve->phase == cms::classroom::SubmissionPhase::upsolve &&
             upsolve->is_late && upsolve->adjusted_score == 100.0,
         "olympiad post-timer submission classified as upsolve");

  if (in_win.has_value() && upsolve.has_value()) {
    cms::classroom::GradeLedger ledger;
    ledger = cms::classroom::merge_gradebook_scores(ledger, *in_win, true);
    ledger = cms::classroom::merge_gradebook_scores(ledger, *upsolve, true);
    expect(ledger.in_window_score == 70.0 && ledger.upsolve_score == 100.0 &&
               ledger.final_score == 70.0 && ledger.is_late,
           "olympiad final score stays in_window_score while tracking upsolve");
  }

  cms::classroom::SubmissionPolicy strict_due;
  strict_due.open_at_us = t0;
  strict_due.due_at_us = t0 + hour;
  strict_due.late_policy = cms::classroom::LatePolicy::disallow;
  expect(!cms::classroom::evaluate_submission(strict_due, t0 + hour + 1, 50.0).has_value(),
         "late_policy=disallow refuses late submission");

  cms::classroom::SubmissionPolicy penalty;
  penalty.open_at_us = t0;
  penalty.due_at_us = t0 + hour;
  penalty.late_policy = cms::classroom::LatePolicy::penalty_per_day;
  penalty.penalty_percent_per_day = 20.0;
  const auto late_1d = cms::classroom::evaluate_submission(penalty, t0 + hour + 100, 100.0);
  expect(late_1d.has_value() && late_1d->days_late == 1 && late_1d->penalty_percent == 20.0 &&
             late_1d->adjusted_score == 80.0,
         "penalty_per_day applies 20% for first late day");

  cms::classroom::SubmissionPolicy past_due;
  past_due.open_at_us = t0;
  past_due.due_at_us = t0 + hour;
  past_due.late_policy = cms::classroom::LatePolicy::disallow;
  expect(!cms::classroom::evaluate_submission(past_due, t0 + hour + 1, 50.0).has_value(),
         "disallow past due still rejected at submitted instant");
}

void test_similarity_engine() {
  const std::string cpp_a = R"(
#include <stdio.h>
int compute_sum(int count, int values[]) {
  int total = 0;
  for (int i = 0; i < count; ++i) {
    if (values[i] % 2 == 0) {
      total += values[i] * 3;
    } else {
      total -= values[i];
    }
  }
  return total;
}
int main() {
  int arr[4] = {1, 2, 3, 4};
  printf("%d\n", compute_sum(4, arr));
  return 0;
}
)";
  const std::string cpp_b = R"(
#include <stdio.h>
// completely renamed copy with different comments and string
int aggregate_items(int len, int items[]) {
  int acc = 0;
  for (int idx = 0; idx < len; ++idx) {
    if (items[idx] % 2 == 0) {
      acc += items[idx] * 9;
    } else {
      acc -= items[idx];
    }
  }
  return acc;
}
int main() {
  int buf[4] = {5, 6, 7, 8};
  printf("ans=%d\n", aggregate_items(4, buf));
  return 0;
}
)";
  const std::string cpp_c = R"(
#include <stdio.h>
int aggregate_data(int n, int data[]) {
  int sum = 0;
  for (int k = 0; k < n; ++k) {
    if (data[k] % 2 == 0) {
      sum += data[k] * 7;
    } else {
      sum -= data[k];
    }
  }
  return sum;
}
int main() {
  int xs[4] = {9, 10, 11, 12};
  printf("%d\n", aggregate_data(4, xs));
  return 0;
}
)";

  const std::vector<cms::classroom::SubmissionSource> cpp_cluster{
      {"01950000-0000-7000-8000-000000000101", "01950000-0000-7000-8000-000000000011",
       cms::classroom::SourceLanguage::cpp, cpp_a},
      {"01950000-0000-7000-8000-000000000102", "01950000-0000-7000-8000-000000000012",
       cms::classroom::SourceLanguage::cpp, cpp_b},
      {"01950000-0000-7000-8000-000000000103", "01950000-0000-7000-8000-000000000013",
       cms::classroom::SourceLanguage::cpp, cpp_c},
  };

  cms::classroom::AnalysisOptions opts;
  opts.kgram = 10;
  opts.window = 5;
  opts.min_score_threshold = 0.6;
  const auto res = cms::classroom::analyze_similarity(cpp_cluster, {}, opts);
  expect(res.has_value(), "Tree-sitter C/C++ similarity succeeded");
  if (res.has_value()) {
    expect(res->pairs.size() == 3, "all 3 clone pairs detected");
    expect(!res->pairs.empty() && res->pairs[0].similarity_score >= 0.8,
           "renamed C/C++ clone scores >= 0.8");
    expect(!res->pairs.empty() && !res->pairs[0].highlights.empty(),
           "clone pair carries line highlights");
    expect(res->clusters.size() == 1 && res->clusters[0].principal_ids.size() == 3,
           "3-student collusion cluster formed");
  }

  const std::string boilerplate = R"(
int read_input(int x, int y, int z) {
  int a = x + y;
  int b = y + z;
  int c = a * b;
  if (c > 0) {
    return c - x;
  }
  return a + b;
}
)";
  const std::vector<cms::classroom::StarterTemplate> templates{
      {cms::classroom::SourceLanguage::c, boilerplate},
  };
  const std::vector<cms::classroom::SubmissionSource> template_only{
      {"01950000-0000-7000-8000-000000000201", "01950000-0000-7000-8000-000000000021",
       cms::classroom::SourceLanguage::c, boilerplate},
      {"01950000-0000-7000-8000-000000000202", "01950000-0000-7000-8000-000000000022",
       cms::classroom::SourceLanguage::c, boilerplate},
  };
  const auto filtered = cms::classroom::analyze_similarity(template_only, templates, opts);
  expect(filtered.has_value() && filtered->pairs.empty(),
         "starter template boilerplate filtered to zero pairs");

  std::vector<cms::classroom::SubmissionSource> idf_cohort;
  for (int i = 0; i < 6; ++i) {
    idf_cohort.push_back(cms::classroom::SubmissionSource{
        "01950000-0000-7000-8000-00000000030" + std::to_string(i),
        "01950000-0000-7000-8000-00000000003" + std::to_string(i),
        cms::classroom::SourceLanguage::c, boilerplate});
  }
  const auto idf_res = cms::classroom::analyze_similarity(idf_cohort, {}, opts);
  expect(idf_res.has_value() && idf_res->pairs.empty(),
         "ubiquitous df/N > 0.60 boilerplate filtered by IDF");

  const std::string py_a =
      "def solve_case(items):\n  total = 0\n  for x in items:\n    if x % 2 == 0:\n      total += x * 3\n  return total\n";
  const std::string py_b =
      "def calc_ans(vals):\n  acc = 0\n  for v in vals:\n    if v % 2 == 0:\n      acc += v * 9\n  return acc\n";
  const auto py_res = cms::classroom::analyze_similarity(
      std::vector<cms::classroom::SubmissionSource>{
          {"p1", "u1", cms::classroom::SourceLanguage::python, py_a},
          {"p2", "u2", cms::classroom::SourceLanguage::python, py_b},
      },
      {}, opts);
  expect(py_res.has_value() && py_res->pairs.size() == 1, "Python clone detected");

  const std::string java_a =
      "class A { int run(int[] xs) { int s = 0; for (int i = 0; i < xs.length; i++) { s += xs[i]; } return s; } }";
  const std::string java_b =
      "class B { int go(int[] ys) { int t = 0; for (int j = 0; j < ys.length; j++) { t += ys[j]; } return t; } }";
  const auto java_res = cms::classroom::analyze_similarity(
      std::vector<cms::classroom::SubmissionSource>{
          {"j1", "u1", cms::classroom::SourceLanguage::java, java_a},
          {"j2", "u2", cms::classroom::SourceLanguage::java, java_b},
      },
      {}, opts);
  expect(java_res.has_value() && java_res->pairs.size() == 1, "Java clone detected");

  const std::string rust_a =
      "fn calc(xs: &[i32]) -> i32 { let mut s = 0; for x in xs { if x % 2 == 0 { s += x; } } s }";
  const std::string rust_b =
      "fn eval(ys: &[i32]) -> i32 { let mut t = 0; for y in ys { if y % 2 == 0 { t += y; } } t }";
  const auto rust_res = cms::classroom::analyze_similarity(
      std::vector<cms::classroom::SubmissionSource>{
          {"r1", "u1", cms::classroom::SourceLanguage::rust, rust_a},
          {"r2", "u2", cms::classroom::SourceLanguage::rust, rust_b},
      },
      {}, opts);
  expect(rust_res.has_value() && rust_res->pairs.size() == 1, "Rust clone detected");
}

void test_live_postgres(std::string_view dsn) {
  cms::db::PoolConfig pool_cfg;
  pool_cfg.dsn = std::string{dsn};
  pool_cfg.min_connections = 1;
  pool_cfg.max_connections = 4;
  pool_cfg.acquire_timeout_ms = 5000;
  pool_cfg.statement_timeout_ms = 5000;
  auto pool = cms::db::PgPool::create(pool_cfg);
  expect(pool.has_value(), "connect to live cms_classroom PG pool");
  if (!pool.has_value()) {
    return;
  }

  constexpr std::string_view owner_id = "01950000-0000-7000-8000-0000000000a1";
  constexpr std::string_view s1 = "01950000-0000-7000-8000-0000000000b1";
  constexpr std::string_view s2 = "01950000-0000-7000-8000-0000000000b2";
  constexpr std::string_view s3 = "01950000-0000-7000-8000-0000000000b3";
  constexpr std::string_view sub1 = "01950000-0000-7000-8000-0000000000c1";
  constexpr std::string_view sub2 = "01950000-0000-7000-8000-0000000000c2";
  constexpr std::string_view sub3 = "01950000-0000-7000-8000-0000000000d3";
  const auto grader = make_service("01950000-0000-7000-8000-0000000000d1", "submission");

  std::string org_id;
  std::string classroom_id;
  std::string assignment_id;
  std::string run_id;
  std::string second_run_id;
  std::string repair_room_id;
  std::string repair_assignment_id_value;

  {
    auto conn = (*pool)->acquire();
    expect(conn.has_value(), "acquire connection");
    auto tx = cms::db::PgTransaction::begin(*conn);
    expect(tx.has_value(), "begin tx");

    const auto boot_admin = make_admin(owner_id, "");
    auto org = cms::classroom::create_organization(
        *tx, boot_admin, {"org-idem-1", "test-school", "Test School", "school.edu"});
    expect(org.has_value(), "create_organization succeeded");
    if (!org.has_value()) {
      return;
    }
    org_id = *org;

    auto org_replay = cms::classroom::create_organization(
        *tx, boot_admin, {"org-idem-1", "test-school", "Test School", "school.edu"});
    expect(org_replay.has_value() && *org_replay == org_id,
           "create_organization idempotent replay");

    const auto admin = make_admin(owner_id, org_id);
    auto room = cms::classroom::create_classroom(
        *tx, admin,
        {"cls-idem-1", org_id, "oi-2026", "=FORMULA_TITLE", "2026", "Camp classroom", "th"});
    expect(room.has_value(), "create_classroom succeeded");
    classroom_id = *room;

    auto got = cms::classroom::get_classroom(*tx, admin, classroom_id);
    expect(got.has_value() && got->member_count == 1 &&
               got->description == "Camp classroom" && got->content_locale == "th" &&
               got->role.has_value() &&
               *got->role == cms::classroom::ClassroomRole::owner,
           "classroom created with owner member and description/role");

    const std::string csv =
        "principal_id,role,display_name,is_external\r\n" + std::string{s1} +
        ",learner,Student One,false\r\n" + std::string{s2} + ",learner,Student Two,false\r\n" +
        std::string{s3} + ",learner,Student Three,true\r\n";
    auto dry = cms::classroom::bulk_import_roster_csv(*tx, admin, classroom_id, csv, true);
    expect(dry.has_value() && dry->added_count == 3 && !dry->was_applied,
           "bulk roster dry-run reports 3 adds without writing");
    auto live = cms::classroom::bulk_import_roster_csv(*tx, admin, classroom_id, csv, false);
    expect(live.has_value() && live->added_count == 3 && live->was_applied,
           "bulk roster live import adds 3 learners");
    auto members = cms::classroom::list_members(*tx, admin, classroom_id, {10, ""});
    bool has_student_name = false;
    if (members.has_value()) {
      for (const auto& member : members->members) {
        if (member.display_name.find("Student") != std::string::npos) {
          has_student_name = true;
        }
      }
    }
    expect(members.has_value() && members->members.size() == 4 && has_student_name,
           "list_members returns display names and roles");
    auto classrooms = cms::classroom::list_classrooms(*tx, admin, org_id, {10, ""});
    expect(classrooms.has_value() && classrooms->classrooms.size() == 1 &&
               classrooms->classrooms[0].role.has_value() &&
               *classrooms->classrooms[0].role == cms::classroom::ClassroomRole::owner,
           "list_classrooms returns org classrooms with role");
    constexpr std::string_view org_owner_id = "01950000-0000-7000-8000-0000000000a8";
    constexpr std::string_view outsider_admin_id = "01950000-0000-7000-8000-0000000000a7";
    auto org_owner_admin = make_admin(org_owner_id, "");
    auto second_org = cms::classroom::create_organization(
        *tx, org_owner_admin, {"org-idem-2", "second-school", "Second School", std::nullopt});
    expect(second_org.has_value(),
           "organization created by admin with no pre-existing membership claim");
    if (second_org.has_value()) {
      auto hydrated_owner = make_admin(org_owner_id, "");
      expect(cms::classroom::hydrate_actor_memberships(*tx, hydrated_owner).has_value() &&
                 hydrated_owner.org_memberships.size() == 1 &&
                 hydrated_owner.org_memberships[0] == *second_org,
             "create_organization enrolls the creating admin as organization owner");
      auto second_room = cms::classroom::create_classroom(
          *tx, hydrated_owner,
          {"cls-org2-1", *second_org, "second-class", "Second Class", "2026", "", "en"});
      expect(second_room.has_value(),
             "organization member admin creates a classroom using the trusted membership");
      auto outsider = make_admin(outsider_admin_id, "");
      expect(cms::classroom::hydrate_actor_memberships(*tx, outsider).has_value() &&
                 outsider.org_memberships.empty(),
             "non-member admin hydrates no organization memberships");
      auto outsider_room = cms::classroom::create_classroom(
          *tx, outsider,
          {"cls-org2-2", *second_org, "denied-class", "Denied Class", "2026", "", "en"});
      expect(!outsider_room.has_value() &&
                 outsider_room.error().code == cms::ErrorCode::permission_denied,
             "non-member admin is denied create_classroom");
    }

    auto ann = cms::classroom::post_announcement(
        *tx, admin,
        {"ann-1", classroom_id, "Welcome", "<script>x()</script>Hello **world**", true});
    expect(ann.has_value(), "post_announcement succeeded");
    auto anns = cms::classroom::list_announcements(*tx, make_learner(s1, classroom_id),
                                                   classroom_id, {10, ""});
    expect(anns.has_value() && anns->announcements.size() == 1 &&
               anns->announcements[0].body_html.find("script") == std::string::npos,
           "learner reads sanitized announcement");

    cms::classroom::NewAssignment new_a;
    new_a.idempotency_key = "asg-1";
    new_a.classroom_id = classroom_id;
    new_a.title = "=MaliciousTitle";
    new_a.task_id = "sum-array";
    new_a.task_version = 1;
    new_a.olympiad_window_seconds = 18000;
    auto asg = cms::classroom::create_assignment(*tx, admin, new_a);
    expect(asg.has_value(), "create_assignment succeeded");
    assignment_id = *asg;

    const auto learner_actor = make_learner(s1, classroom_id);
    auto denied_acc = cms::classroom::set_student_accommodation(
        *tx, learner_actor, {"acc-bad", assignment_id, std::string{s1}, 1800, std::nullopt, "x"});
    expect(!denied_acc.has_value() &&
               denied_acc.error().code == cms::ErrorCode::permission_denied,
           "learner denied set_student_accommodation");

    auto acc = cms::classroom::set_student_accommodation(
        *tx, admin, {"acc-1", assignment_id, std::string{s1}, 1800, std::nullopt, "extra time"});
    expect(acc.has_value(), "admin set_student_accommodation succeeded");
    auto denied_read_acc =
        cms::classroom::get_student_accommodation(*tx, learner_actor, assignment_id, s1);
    expect(!denied_read_acc.has_value(), "learner denied get_student_accommodation");

    auto timer = cms::classroom::start_olympiad_timer(
        *tx, learner_actor, {"timer-1", assignment_id, std::string{s1}});
    expect(timer.has_value() && timer->is_active &&
               (timer->ends_at_us - timer->started_at_us) ==
                   (18000LL + 1800LL) * cms::classroom::MICROS_PER_SECOND,
           "5h Olympiad timer includes 30m accommodation extra time");

    auto double_start = cms::classroom::start_olympiad_timer(
        *tx, learner_actor, {"timer-2", assignment_id, std::string{s1}});
    expect(!double_start.has_value() && double_start.error().code == cms::ErrorCode::conflict,
           "double-start without matching idempotency key fails conflict");

    auto graded = cms::classroom::record_graded_submission(
        *tx, grader, {assignment_id, std::string{s1}, 85.0, std::nullopt});
    expect(graded.has_value() && graded->entry.in_window_score == 85.0 &&
               graded->entry.final_score == 85.0,
           "in-window graded submission recorded");

    auto expired = tx->exec_params(
        "UPDATE olympiad_timer_sessions"
        "   SET started_at = now() - interval '7 hours', ends_at = now() - interval '1 hour'"
        " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid",
        std::array<cms::db::PgParam, 2>{cms::db::PgParam::text(assignment_id),
                                        cms::db::PgParam::text(s1)});
    expect(expired.has_value(), "expired timer for upsolve check");

    auto upsolved = cms::classroom::record_graded_submission(
        *tx, grader, {assignment_id, std::string{s1}, 100.0, std::nullopt});
    expect(upsolved.has_value() && upsolved->entry.in_window_score == 85.0 &&
               upsolved->entry.upsolve_score == 100.0 && upsolved->entry.final_score == 85.0 &&
               upsolved->entry.is_late,
           "upsolve submission separated from official in_window_score");

    auto gb = cms::classroom::get_gradebook(*tx, admin, classroom_id, {2, ""});
    expect(gb.has_value() && gb->rows.size() == 2 && gb->page_info.has_more,
           "gradebook paginated");
    expect(gb.has_value() && gb->rows[0].display_name.find("Student") != std::string::npos &&
               gb->rows[0].cells[0].max_score == 100.0,
           "gradebook rows carry display names and max_score");
    auto learner_assignments = cms::classroom::list_assignments_for_learner(
        *tx, learner_actor, classroom_id, {10, ""}, s1);
    expect(learner_assignments.has_value() && learner_assignments->assignments.size() == 1 &&
               learner_assignments->assignments[0].status == "open" &&
               learner_assignments->assignments[0].is_submitted &&
               learner_assignments->assignments[0].score == 85.0 &&
               learner_assignments->assignments[0].max_score == 100.0,
           "list_assignments_for_learner returns status, submission and score");
    auto eligible = cms::classroom::evaluate_submission_eligibility(
        *tx, make_service("01950000-0000-7000-8000-0000000000d1", "submission"),
        classroom_id, assignment_id, s2);
    expect(eligible.has_value() && !eligible->allowed &&
               eligible->denial_code == "timer_not_started" &&
               eligible->extra_time_seconds == 0,
           "eligibility reports timer_not_started before accommodation");
    auto not_member = cms::classroom::evaluate_submission_eligibility(
        *tx, make_service("01950000-0000-7000-8000-0000000000d1", "submission"),
        classroom_id, assignment_id, "01950000-0000-7000-8000-0000000000ff");
    expect(not_member.has_value() && not_member->denial_code == "not_member",
           "eligibility rejects a non-member");

    auto csv_export = cms::classroom::export_gradebook_csv(*tx, admin, classroom_id);
    expect(csv_export.has_value() &&
               csv_export->csv.find("'=MaliciousTitle") != std::string::npos,
           "exported CSV neutralizes formula injection in header");

    cms::classroom::SimilarityRunRequest run_req;
    run_req.idempotency_key = "sim-1";
    run_req.classroom_id = classroom_id;
    run_req.assignment_id = assignment_id;
    run_req.languages = {cms::classroom::SourceLanguage::cpp};
    run_req.winnow_kgram = 10;
    run_req.winnow_window = 5;
    run_req.min_score_threshold = 0.6;
    auto run1 = cms::classroom::trigger_similarity_run(*tx, admin, run_req);
    expect(run1.has_value(), "similarity run 1 queued");
    run_id = run1->run_id;

    run_req.idempotency_key = "sim-2";
    auto run2 = cms::classroom::trigger_similarity_run(*tx, admin, run_req);
    expect(run2.has_value(), "similarity run 2 queued");
    if (run2.has_value()) {
      second_run_id = run2->run_id;
    }

    run_req.idempotency_key = "sim-3";
    auto run3 = cms::classroom::trigger_similarity_run(*tx, admin, run_req);
    expect(!run3.has_value() && run3.error().code == cms::ErrorCode::conflict,
           "3rd concurrent org similarity run refused");

    expect(tx->commit().has_value(), "commit setup transaction");
  }

  std::vector<cms::classroom::SubmissionSource> oversize_cohort;
  oversize_cohort.reserve(cms::classroom::MAX_RUN_COHORT_SOURCES + 1);
  for (std::size_t i = 0; i <= cms::classroom::MAX_RUN_COHORT_SOURCES; ++i) {
    oversize_cohort.push_back(cms::classroom::SubmissionSource{
        "sub-" + std::to_string(i), "pri-" + std::to_string(i),
        cms::classroom::SourceLanguage::c, "int main() { return 0; }"});
  }
  {
    expect(!second_run_id.empty(), "second queued run captured");
    auto too_big =
        cms::classroom::execute_similarity_run(**pool, grader, second_run_id, oversize_cohort, {});
    expect(!too_big.has_value() && too_big.error().code == cms::ErrorCode::invalid_argument &&
               too_big.error().message.find("100-source") != std::string::npos,
           "cohort over 100 sources rejected naming the source limit");
  }
  {
    std::string byte_run_id;
    {
      auto conn = (*pool)->acquire();
      auto tx = cms::db::PgTransaction::begin(*conn);
      auto admin = make_admin(owner_id, org_id);
      cms::classroom::SimilarityRunRequest byte_req;
      byte_req.idempotency_key = "sim-bytes";
      byte_req.classroom_id = classroom_id;
      byte_req.assignment_id = assignment_id;
      byte_req.languages = {cms::classroom::SourceLanguage::cpp};
      byte_req.winnow_kgram = 10;
      byte_req.winnow_window = 5;
      auto ticket = cms::classroom::trigger_similarity_run(*tx, admin, byte_req);
      expect(ticket.has_value(), "byte-cap similarity run queued");
      if (ticket.has_value()) {
        byte_run_id = ticket->run_id;
      }
      expect(tx->commit().has_value(), "commit byte-cap run tx");
    }
    std::vector<cms::classroom::SubmissionSource> heavy_cohort;
    const std::size_t source_count =
        cms::classroom::MAX_RUN_COHORT_SOURCE_BYTES / cms::classroom::MAX_SOURCE_BYTES + 1U;
    heavy_cohort.reserve(source_count);
    for (std::size_t i = 0; i < source_count; ++i) {
      heavy_cohort.push_back(cms::classroom::SubmissionSource{
          "sub-byte-" + std::to_string(i), "pri-byte-" + std::to_string(i),
          cms::classroom::SourceLanguage::cpp,
          std::string(cms::classroom::MAX_SOURCE_BYTES, 'x')});
    }
    auto too_heavy = cms::classroom::execute_similarity_run(**pool, grader, byte_run_id,
                                                            heavy_cohort, {});
    expect(!too_heavy.has_value() &&
               too_heavy.error().code == cms::ErrorCode::invalid_argument &&
               too_heavy.error().message.find("33554432-byte") != std::string::npos,
           "cohort over 32 MiB rejected naming the byte limit");
  }
  {
    std::string per_source_run_id;
    {
      auto conn = (*pool)->acquire();
      auto tx = cms::db::PgTransaction::begin(*conn);
      auto admin = make_admin(owner_id, org_id);
      cms::classroom::SimilarityRunRequest req;
      req.idempotency_key = "sim-per-source";
      req.classroom_id = classroom_id;
      req.assignment_id = assignment_id;
      req.languages = {cms::classroom::SourceLanguage::cpp};
      req.winnow_kgram = 10;
      req.winnow_window = 5;
      auto ticket = cms::classroom::trigger_similarity_run(*tx, admin, req);
      expect(ticket.has_value(), "per-source cap run queued");
      if (ticket.has_value()) {
        per_source_run_id = ticket->run_id;
      }
      expect(tx->commit().has_value(), "commit per-source cap tx");
    }
    std::vector<cms::classroom::SubmissionSource> oversize_source{
        {"sub-oversize", "pri-oversize", cms::classroom::SourceLanguage::cpp,
         std::string(cms::classroom::MAX_SOURCE_BYTES + 1U, 'x')}};
    auto too_big_source = cms::classroom::execute_similarity_run(
        **pool, grader, per_source_run_id, oversize_source, {});
    expect(!too_big_source.has_value() &&
               too_big_source.error().code == cms::ErrorCode::invalid_argument &&
               too_big_source.error().message.find("524288-byte per-source") !=
                   std::string::npos,
           "cohort with a source over 512 KiB rejected naming the per-source limit");
  }
  {
    std::string deadline_run_id;
    {
      auto conn = (*pool)->acquire();
      auto tx = cms::db::PgTransaction::begin(*conn);
      auto admin = make_admin(owner_id, org_id);
      cms::classroom::SimilarityRunRequest req;
      req.idempotency_key = "sim-deadline";
      req.classroom_id = classroom_id;
      req.assignment_id = assignment_id;
      req.languages = {cms::classroom::SourceLanguage::cpp};
      req.winnow_kgram = 10;
      req.winnow_window = 5;
      auto ticket = cms::classroom::trigger_similarity_run(*tx, admin, req);
      expect(ticket.has_value(), "deadline run queued");
      if (ticket.has_value()) {
        deadline_run_id = ticket->run_id;
      }
      expect(tx->commit().has_value(), "commit deadline run tx");
    }
    std::vector<cms::classroom::SubmissionSource> deadline_cohort{
        {"sub-dl-1", "pri-dl-1", cms::classroom::SourceLanguage::cpp,
         "int main() { return 0; }"},
        {"sub-dl-2", "pri-dl-2", cms::classroom::SourceLanguage::cpp,
         "int f() { return 1; }"}};
    const auto began = std::chrono::steady_clock::now();
    auto expired = cms::classroom::execute_similarity_run_within(
        **pool, grader, deadline_run_id, deadline_cohort, {},
        began - std::chrono::milliseconds{1});
    const auto elapsed = std::chrono::steady_clock::now() - began;
    expect(!expired.has_value() &&
               expired.error().message.find("similarity run deadline exceeded") !=
                   std::string::npos &&
               elapsed < std::chrono::seconds{2},
           "expired similarity run deadline aborts promptly naming the deadline");
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    auto status = tx->exec_params(
        "SELECT status FROM similarity_runs WHERE id = $1::uuid",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(deadline_run_id)});
    expect(status.has_value() && status->row_count() == 1 && status->text(0, 0) == "failed",
           "deadline-expired run is marked failed");
    static_cast<void>(tx->commit());
  }
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const auto admin = make_admin(owner_id, org_id);
    const auto owner_id_string = std::string{owner_id};
    const auto s2_string = std::string{s2};
    const auto gb_actor = [&]() {
      auto a = admin;
      a.managed_classrooms.emplace_back(classroom_id);
      return a;
    }();
    const auto s2_learner = make_learner(s2, classroom_id);

    auto demote = cms::classroom::upsert_member(
        *tx, gb_actor, classroom_id, owner_id, cms::classroom::ClassroomRole::learner);
    expect(!demote.has_value() && demote.error().code == cms::ErrorCode::conflict,
           "last classroom owner cannot be demoted");
    auto hire = cms::classroom::upsert_member(
        *tx, gb_actor, classroom_id, s2_string, cms::classroom::ClassroomRole::teacher);
    expect(hire.has_value(), "owner promotes a teacher");
    auto demote_owner = cms::classroom::upsert_member(
        *tx, s2_learner, classroom_id, owner_id_string, cms::classroom::ClassroomRole::learner);
    expect(!demote_owner.has_value(), "teacher cannot demote owner");
    auto restore_s2 = cms::classroom::upsert_member(
        *tx, gb_actor, classroom_id, s2_string, cms::classroom::ClassroomRole::learner);
    expect(restore_s2.has_value(), "owner restores learner role");

    cms::classroom::NewAssignment keyed;
    keyed.idempotency_key = "asg-digest";
    keyed.classroom_id = classroom_id;
    keyed.title = "Digest A";
    keyed.task_id = "digest-task";
    keyed.olympiad_window_seconds = 18000;
    auto digest_a = cms::classroom::create_assignment(*tx, gb_actor, keyed);
    expect(digest_a.has_value(), "digest baseline assignment created");
    keyed.olympiad_window_seconds = 36000;
    auto digest_other = cms::classroom::create_assignment(*tx, gb_actor, keyed);
    expect(!digest_other.has_value() && digest_other.error().code == cms::ErrorCode::conflict,
           "assignment idempotency digest covers every persisted field");
    auto replay_same = cms::classroom::create_assignment(
        *tx, gb_actor,
        {"asg-1", classroom_id, "=MaliciousTitle", "sum-array", 1,
         cms::classroom::ScoringMode::best_per_subtask, std::nullopt, std::nullopt,
         cms::classroom::LatePolicy::allow_full, 0.0, 18000});
    for (std::size_t i = 0; i + 2 < cms::classroom::MAX_ASSIGNMENTS_PER_CLASSROOM; ++i) {
      cms::classroom::NewAssignment extra;
      extra.idempotency_key = "asg-cap-" + std::to_string(i);
      extra.classroom_id = classroom_id;
      extra.title = "Cap " + std::to_string(i);
      extra.task_id = "cap-task-" + std::to_string(i);
      extra.olympiad_window_seconds = 18000;
      auto created = cms::classroom::create_assignment(*tx, gb_actor, extra);
      if (!created.has_value() && i > 0) {
        expect(false, "assignment cap should not block below limit");
        break;
      }
    }
    auto room2 = cms::classroom::create_classroom(
        *tx, gb_actor, {"cls-idem-2", org_id, "oi-2026-b", "Repair Class", "2026"});
    expect(room2.has_value(), "second classroom created for repair tests");
    if (room2.has_value()) {
      repair_room_id = *room2;
      cms::classroom::NewAssignment repair_assignment;
      repair_assignment.idempotency_key = "asg-repair";
      repair_assignment.classroom_id = repair_room_id;
      repair_assignment.title = "Repair";
      repair_assignment.task_id = "repair-task";
      repair_assignment.olympiad_window_seconds = 18000;
      auto repair_assignment_id =
          cms::classroom::create_assignment(*tx, gb_actor, repair_assignment);
      expect(repair_assignment_id.has_value(), "repair assignment created");
      if (repair_assignment_id.has_value()) {
        repair_assignment_id_value = *repair_assignment_id;
      }
      auto second_learner = make_learner(s2, repair_room_id);
      (void)second_learner;
    } else {
      (void)gb_actor;
    }
    auto over = cms::classroom::create_assignment(
        *tx, gb_actor,
        {"asg-over", classroom_id, "Over", "cap-over", 1, cms::classroom::ScoringMode::best_per_subtask,
         std::nullopt, std::nullopt, cms::classroom::LatePolicy::allow_full, 0.0, 18000});
    expect(!over.has_value() && over.error().code == cms::ErrorCode::conflict,
           "assignment cap enforced");
    expect(replay_same.has_value() && *replay_same == assignment_id,
           "unchanged assignment request replays");
    if (!repair_room_id.empty()) {
      auto enrolled = cms::classroom::upsert_member(
          *tx, gb_actor, repair_room_id, s2_string, cms::classroom::ClassroomRole::learner);
      expect(enrolled.has_value(), "learner enrolled in repair classroom");
      auto second_learner = make_learner(s2, repair_room_id);
      auto repair_acc = cms::classroom::set_student_accommodation(
          *tx, gb_actor, {"repair-acc", repair_assignment_id_value, std::string{s2}, 600,
                          std::nullopt, "ext"});
      expect(repair_acc.has_value(), "repair accommodation created");
      auto repair_timer = cms::classroom::start_olympiad_timer(
          *tx, second_learner, {"repair-timer", repair_assignment_id_value, std::string{s2}});
      expect(repair_timer.has_value(), "repair timer started");
    }

    auto acc2 = cms::classroom::set_student_accommodation(
        *tx, gb_actor, {"acc-2", assignment_id, std::string{s2}, 600, std::nullopt, "ext"});
    expect(acc2.has_value(), "accommodation granted to s2");

    expect(tx->commit().has_value(), "commit repair setup tx");
  }
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const auto submission_service = make_service("01950000-0000-7000-8000-0000000000d1", "submission");
    auto accommodated = cms::classroom::evaluate_submission_eligibility(
        *tx, submission_service, classroom_id, assignment_id, s2);
    expect(accommodated.has_value() && !accommodated->allowed &&
               accommodated->denial_code == "timer_not_started" &&
               accommodated->extra_time_seconds == 600,
           "eligibility picks up accommodation extra time");
    auto in_window = cms::classroom::evaluate_submission_eligibility(
        *tx, submission_service, repair_room_id, repair_assignment_id_value, s2);
    expect(in_window.has_value() && in_window->allowed && in_window->in_olympiad_window &&
               in_window->denial_code == "ok",
           "eligibility allows in-window olympiad learner");
    auto mismatch = cms::classroom::evaluate_submission_eligibility(
        *tx, submission_service, classroom_id, repair_assignment_id_value, s2);
    expect(mismatch.has_value() && !mismatch->allowed &&
               mismatch->denial_code == "assignment_mismatch",
           "eligibility rejects assignment from another classroom");
    expect(tx->commit().has_value(), "commit eligibility tx");
  }

  const std::string clone_a =
      "int f(int n, int a[]) { int s = 0; for (int i = 0; i < n; ++i) { if (a[i] % 2 == 0) s += a[i]; } return s; }";
  const std::string clone_b =
      "int g(int m, int b[]) { int t = 0; for (int j = 0; j < m; ++j) { if (b[j] % 2 == 0) t += b[j]; } return t; }";
  const std::string clone_c =
      "int h(int k, int c[]) { int u = 0; for (int p = 0; p < k; ++p) { if (c[p] % 2 == 0) u += c[p]; } return u; }";
  std::vector<cms::classroom::SubmissionSource> cohort{
      {std::string{sub2}, std::string{s2}, cms::classroom::SourceLanguage::cpp, clone_b},
      {std::string{sub1}, std::string{s1}, cms::classroom::SourceLanguage::cpp, clone_a},
      {std::string{sub3}, std::string{s3}, cms::classroom::SourceLanguage::cpp, clone_c},
  };
  auto exec = cms::classroom::execute_similarity_run(**pool, grader, run_id, cohort, {});
  expect(exec.has_value() && exec->pair_count == 3 && exec->cluster_count == 1,
         "execute_similarity_run persisted 3 pairs and 1 cluster");
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const auto admin = make_admin(owner_id, org_id);
    auto manager = admin;
    manager.managed_classrooms.emplace_back(classroom_id);
    manager.managed_classrooms.emplace_back(repair_room_id);
    auto violation = tx->exec_params(
        "UPDATE olympiad_timer_sessions SET started_at = now() - interval '2 hours', ends_at = now() - interval '1 hour'"
        " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid",
        std::array<cms::db::PgParam, 2>{cms::db::PgParam::text(repair_assignment_id_value),
                                        cms::db::PgParam::text(s2)});
    expect(violation.has_value(), "repair timer expired for accommodation test");
    auto extend = cms::classroom::set_student_accommodation(
        *tx, manager, {"repair-acc-2", repair_assignment_id_value, std::string{s2}, 900,
                       std::nullopt, "ext"});
    expect(extend.has_value(), "accommodation update accepted");
    auto timer_view = cms::classroom::get_olympiad_timer(
        *tx, manager, repair_assignment_id_value, s2);
    expect(timer_view.has_value() && !timer_view->is_active &&
               timer_view->ends_at_us == timer_view->started_at_us + 3600LL * cms::classroom::MICROS_PER_SECOND,
           "expired timer is not extended by accommodation");
    auto future_instant = cms::classroom::record_graded_submission(
        *tx, grader,
        {repair_assignment_id_value, std::string{s2}, 80.0,
         std::numeric_limits<std::int64_t>::max()});
    expect(!future_instant.has_value() &&
               future_instant.error().code == cms::ErrorCode::invalid_argument,
           "future submission instant rejected");
    auto timer_now = cms::classroom::get_olympiad_timer(
        *tx, manager, repair_assignment_id_value, s2);
    expect(timer_now.has_value(), "timer read for submitted instant");
    const std::int64_t inside_instant =
        timer_now.has_value()
            ? timer_now->ends_at_us - 100LL * cms::classroom::MICROS_PER_SECOND
            : 0LL;
    auto past_instant = cms::classroom::record_graded_submission(
        *tx, grader,
        {repair_assignment_id_value, std::string{s2}, 80.0, inside_instant});
    expect(past_instant.has_value() && !past_instant->decision.is_late &&
               past_instant->decision.phase == cms::classroom::SubmissionPhase::in_window,
           "submission graded against supplied instant, not now");
    expect(tx->commit().has_value(), "commit repair behavior tx");
  }
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const auto admin = make_admin(owner_id, org_id);
    auto manager = admin;
    manager.managed_classrooms.emplace_back(classroom_id);
    auto learner_actor = make_learner(s2, classroom_id);
    auto review_res = cms::classroom::get_similarity_run(*tx, learner_actor, run_id, {10, ""});
    expect(!review_res.has_value() &&
               review_res.error().code == cms::ErrorCode::permission_denied,
           "learner cannot read similarity run");
    auto sweep = tx->exec_params(
        "UPDATE similarity_runs SET created_at = now() - interval '2 hours' WHERE id = $1::uuid",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(run_id)});
    expect(sweep.has_value(), "age run for stale sweep");
    expect(tx->commit().has_value(), "commit age tx");
  }
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const auto admin = make_admin(owner_id, org_id);
    auto manager = admin;
    manager.managed_classrooms.emplace_back(classroom_id);
    cms::classroom::SimilarityRunRequest stale_req;
    stale_req.idempotency_key = "sim-stale";
    stale_req.classroom_id = classroom_id;
    stale_req.assignment_id = assignment_id;
    stale_req.languages = {cms::classroom::SourceLanguage::cpp};
    stale_req.winnow_kgram = 10;
    stale_req.winnow_window = 5;
    stale_req.min_score_threshold = 0.6;
    auto retrigger = cms::classroom::trigger_similarity_run(*tx, manager, stale_req);
    expect(retrigger.has_value() && !retrigger->run_id.empty(), "stale sweep permits new run");
    if (retrigger.has_value()) {
      second_run_id = retrigger->run_id;
    }
    expect(tx->commit().has_value(), "commit retrigger tx");
  }
  {
    auto bad = cms::classroom::execute_similarity_run(**pool, grader, run_id, cohort, {});
    expect(!bad.has_value() && bad.error().code == cms::ErrorCode::conflict,
           "stale-failed run cannot complete and emit duplicate event");
  }


  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const auto admin = make_admin(owner_id, org_id);
    auto view = cms::classroom::get_similarity_run(*tx, admin, run_id, {2, ""});
    expect(view.has_value() && view->status == cms::classroom::SimilarityRunStatus::completed &&
               view->pairs.size() == 2 && view->page_info.has_more &&
               view->clusters.size() == 1 &&
               view->pairs[0].left_submission_id < view->pairs[0].right_submission_id,
           "paginated similarity run read with canonical ordering");
    auto manager_actor = admin;
    manager_actor.managed_classrooms.emplace_back(classroom_id);
    auto runs = cms::classroom::list_similarity_runs(*tx, manager_actor, classroom_id, "", {10, ""});
    bool found_completed = false;
    if (runs.has_value()) {
      for (const auto& item : runs->runs) {
        if (item.status == cms::classroom::SimilarityRunStatus::completed &&
            item.pair_count == 3 && item.cluster_count == 1) {
          found_completed = true;
        }
      }
    }
    expect(runs.has_value() && !runs->runs.empty() && found_completed,
           "list_similarity_runs returns completed run with counts");

    auto outbox = tx->exec_params(
        "SELECT subject, payload_proto_type, octet_length(payload_bytes)::text"
        "  FROM outbox_events WHERE aggregate_id = $1",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(run_id)});
    expect(outbox.has_value() && outbox->row_count() == 1 &&
               outbox->text(0, 0) == "cms.domain.classroom.similarity_completed" &&
               outbox->text(0, 1) == "cms.v1.SimilarityRunCompletedEvent",
           "SimilarityRunCompletedEvent persisted in outbox_events");

    auto review = cms::classroom::record_similarity_review_decision(
        *tx, admin, view->pairs[0].pair_id, cms::classroom::SimilarityReviewStatus::confirmed,
        "verified clone");
    expect(review.has_value(), "similarity review decision persisted");

    const auto erasure_service = make_erasure_service("01950000-0000-7000-8000-0000000000e1");
    auto denied_erase = cms::classroom::handle_account_closed(*tx, make_learner(s1, classroom_id), s1);
    expect(!denied_erase.has_value() &&
               denied_erase.error().code == cms::ErrorCode::permission_denied,
           "learner denied handle_account_closed");
    auto caps_denied = cms::classroom::handle_account_closed(*tx, make_service(owner_id, "auth"), s1);
    expect(!caps_denied.has_value() && caps_denied.error().code == cms::ErrorCode::permission_denied,
           "service without user:write denied handle_account_closed");
    auto org_member_fixture = tx->exec_params(
        "INSERT INTO organization_members (organization_id, principal_id, role)"
        " VALUES ($1::uuid, $2::uuid, 'teacher')",
        std::array<cms::db::PgParam, 2>{cms::db::PgParam::text(org_id),
                                        cms::db::PgParam::text(s1)});
    expect(org_member_fixture.has_value(), "organization membership fixture for erasure");
    auto erased = cms::classroom::handle_account_closed(*tx, erasure_service, s1);
    expect(erased.has_value() && erased->accommodations_deleted == 1 &&
               erased->organization_memberships_deleted == 1 &&
               erased->memberships_deleted == 1 && erased->timer_sessions_deleted == 1 &&
               erased->gradebook_entries_deleted == 1 && erased->similarity_pairs_deleted == 2 &&
               erased->similarity_clusters_deleted == 1,
           "handle_account_closed erased all personal and similarity rows for s1");

    auto leftover = tx->exec_params(
        "SELECT count(*)::text FROM similarity_pairs"
        " WHERE left_principal_id = $1::uuid OR right_principal_id = $1::uuid",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(s1)});
    expect(leftover.has_value() && leftover->text(0, 0) == "0",
           "zero similarity pairs reference erased principal");
    expect(tx->commit().has_value(), "commit verification and erasure tx");
  }
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const auto admin = make_admin(owner_id, org_id);
    constexpr std::string_view teacher_id = "01950000-0000-7000-8000-0000000000b8";
    auto owner_actor = admin;
    owner_actor.managed_classrooms.emplace_back(classroom_id);
    auto promoted = cms::classroom::upsert_member(
        *tx, owner_actor, classroom_id, teacher_id, cms::classroom::ClassroomRole::teacher,
        "Teacher One", std::optional<bool>{false});
    expect(promoted.has_value(), "teacher member added to classroom A");

    auto teacher = cms::authz::ActorContext{};
    teacher.principal_id = std::string{teacher_id};
    teacher.kind = cms::authz::ActorKind::teacher;
    teacher.effective_caps.grant(cms::authz::Capability::classroom_read);
    teacher.effective_caps.grant(cms::authz::Capability::classroom_manage);
    teacher.effective_caps.grant(cms::authz::Capability::similarity_review);
    auto hydrated = cms::classroom::hydrate_actor_memberships(*tx, teacher);
    expect(hydrated.has_value() && teacher.classroom_memberships.size() == 1 &&
               teacher.classroom_memberships[0] == classroom_id &&
               teacher.managed_classrooms.size() == 1 &&
               teacher.managed_classrooms[0] == classroom_id,
           "hydrate_actor_memberships fills teacher memberships from the database");
    auto own_room = cms::classroom::get_classroom(*tx, teacher, classroom_id);
    expect(own_room.has_value() && own_room->role.has_value() &&
               *own_room->role == cms::classroom::ClassroomRole::teacher,
           "teacher reads own classroom with the member role");
    auto teacher_list = cms::classroom::list_classrooms(*tx, teacher, "", {10, ""});
    expect(teacher_list.has_value() && teacher_list->classrooms.size() == 1 &&
               teacher_list->classrooms[0].classroom_id == classroom_id,
           "teacher lists only classrooms where they hold a membership");
    auto other_room = cms::classroom::get_classroom(*tx, teacher, repair_room_id);
    expect(!other_room.has_value() &&
               other_room.error().code == cms::ErrorCode::permission_denied,
           "teacher in classroom A cannot read classroom B");
    expect(!cms::classroom::list_members(*tx, teacher, repair_room_id, {10, ""}).has_value(),
           "teacher in classroom A cannot list classroom B members");
    expect(!cms::classroom::list_assignments(*tx, teacher, repair_room_id, {10, ""}).has_value(),
           "teacher in classroom A cannot list classroom B assignments");
    expect(!cms::classroom::get_gradebook(*tx, teacher, repair_room_id, {10, ""}).has_value(),
           "teacher in classroom A cannot read classroom B gradebook");
    auto foreign_eligibility = cms::classroom::evaluate_submission_eligibility(
        *tx, teacher, repair_room_id, repair_assignment_id_value, s2);
    expect(!foreign_eligibility.has_value() &&
               foreign_eligibility.error().code == cms::ErrorCode::permission_denied,
           "teacher in classroom A cannot evaluate eligibility in classroom B");
    auto own_eligibility = cms::classroom::evaluate_submission_eligibility(
        *tx, teacher, classroom_id, assignment_id, s2);
    expect(own_eligibility.has_value(),
           "teacher may evaluate eligibility in their own classroom");
    auto non_manager_teacher = cms::authz::ActorContext{};
    non_manager_teacher.principal_id = std::string{teacher_id};
    non_manager_teacher.kind = cms::authz::ActorKind::teacher;
    non_manager_teacher.effective_caps.grant(cms::authz::Capability::classroom_read);
    expect(cms::classroom::hydrate_actor_memberships(*tx, non_manager_teacher).has_value(),
           "hydrate non-manager teacher memberships");
    auto denied_scores = cms::classroom::list_assignments_for_learner(
        *tx, non_manager_teacher, classroom_id, {10, ""}, s2);
    expect(!denied_scores.has_value() &&
               denied_scores.error().code == cms::ErrorCode::permission_denied,
           "teacher without classroom:manage cannot read another principal's scores");
    auto manager_scores = cms::classroom::list_assignments_for_learner(
        *tx, teacher, classroom_id, {10, ""}, s2);
    expect(manager_scores.has_value(),
           "teacher holding classroom:manage may read learner scores in their classroom");

    auto learner = make_learner(s2, classroom_id);
    expect(cms::classroom::hydrate_actor_memberships(*tx, learner).has_value(),
           "hydrate learner memberships");
    auto denied_gradebook = cms::classroom::get_gradebook(*tx, learner, classroom_id, {10, ""});
    expect(!denied_gradebook.has_value() &&
               denied_gradebook.error().code == cms::ErrorCode::permission_denied,
           "learner cannot read the gradebook");
    auto foreign_scores = cms::classroom::list_assignments_for_learner(
        *tx, learner, classroom_id, {10, ""}, s1);
    expect(!foreign_scores.has_value() &&
               foreign_scores.error().code == cms::ErrorCode::permission_denied,
           "learner cannot read another learner's assignment scores");
    auto learner_b = make_learner(s3, classroom_id);
    expect(cms::classroom::hydrate_actor_memberships(*tx, learner_b).has_value(),
           "hydrate second learner memberships");
    expect(!cms::classroom::get_classroom(*tx, learner_b, repair_room_id).has_value(),
           "learner in classroom A cannot read classroom B");

    auto service = make_service("01950000-0000-7000-8000-0000000000d1", "submission");
    auto service_room = cms::classroom::get_classroom(*tx, service, classroom_id);
    expect(!service_room.has_value() &&
               service_room.error().code == cms::ErrorCode::permission_denied,
           "non-member service cannot read a classroom");
    auto service_list = cms::classroom::list_classrooms(*tx, service, "", {10, ""});
    expect(service_list.has_value() && service_list->classrooms.empty(),
           "non-member service lists no classrooms");
    expect(!cms::classroom::list_members(*tx, service, classroom_id, {10, ""}).has_value(),
           "non-member service cannot list classroom members");
    auto service_eligibility = cms::classroom::evaluate_submission_eligibility(
        *tx, service, classroom_id, assignment_id, s2);
    expect(service_eligibility.has_value(),
           "submission service may still evaluate eligibility for a learner");

    constexpr std::string_view org_admin_id = "01950000-0000-7000-8000-0000000000a9";
    auto org_admin = make_admin(org_admin_id, org_id);
    auto admin_room = cms::classroom::get_classroom(*tx, org_admin, classroom_id);
    expect(admin_room.has_value() && !admin_room->role.has_value(),
           "non-member org admin reads a classroom without an invented role");
    auto admin_list = cms::classroom::list_classrooms(*tx, org_admin, org_id, {10, ""});
    bool roles_absent = admin_list.has_value() && admin_list->classrooms.size() == 2;
    if (admin_list.has_value()) {
      for (const auto& row : admin_list->classrooms) {
        roles_absent = roles_absent && !row.role.has_value();
      }
    }
    expect(roles_absent, "non-member org admin lists org classrooms without role fallback");
    auto foreign_admin = make_admin("01950000-0000-7000-8000-0000000000aa",
                                    "01950000-0000-7000-8000-0000000000ee");
    expect(!cms::classroom::get_classroom(*tx, foreign_admin, classroom_id).has_value(),
           "admin of another organization cannot read the classroom");
    expect(tx->commit().has_value(), "commit cross-classroom authz tx");
  }
}

}  // namespace

int main() {
  test_event_mesh_contract();
  test_csv_caps_and_formula_neutralization();
  test_announcement_sanitizer();
  test_timer_and_late_policy();
  test_similarity_engine();

  const char* dsn = std::getenv("CMS_WAVE3_CLASSROOM_DSN");
  if (dsn != nullptr && std::string_view{dsn}.size() > 0) {
    test_live_postgres(dsn);
  } else {
    std::cout << "CMS_WAVE3_CLASSROOM_DSN not set; skipped live PG tests\n";
  }

  if (g_failures > 0) {
    std::cerr << g_failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "All cms_classroom tests passed\n";
  return 0;
}
