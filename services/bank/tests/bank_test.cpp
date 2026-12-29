#include <cms/bank/glicko2.hpp>
#include <cms/bank/cache.hpp>
#include <cms/bank/mathml_sanitizer.hpp>
#include <cms/bank/task_bank.hpp>
#include <cms/bank/task_manifest.hpp>
#include <cms/bank/event_mesh.hpp>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

#include <sodium.h>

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

class ScopedEnvValue {
 public:
  ScopedEnvValue(std::string name, const std::string& value) : name_(std::move(name)) {
    if (const auto* prior = std::getenv(name_.c_str()); prior != nullptr) {
      had_prior_ = true;
      prior_ = prior;
    }
    ::setenv(name_.c_str(), value.c_str(), 1);
  }
  ScopedEnvValue(const ScopedEnvValue&) = delete;
  auto operator=(const ScopedEnvValue&) -> ScopedEnvValue& = delete;
  ~ScopedEnvValue() {
    if (had_prior_) {
      ::setenv(name_.c_str(), prior_.c_str(), 1);
    } else {
      ::unsetenv(name_.c_str());
    }
  }

 private:
  std::string name_;
  std::string prior_;
  bool had_prior_{false};
};

void test_cache_config_env() {
  auto dir = std::filesystem::temp_directory_path() /
             ("cms_bank_cache_cfg_" + std::to_string(static_cast<long long>(::getpid())));
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  {
    std::ofstream password_file{dir / "valkey_password"};
    password_file << "secret-value\n";
  }
  const auto url = ScopedEnvValue{"CMS_VALKEY_URL", "rediss://valkey:6379"};
  const auto password = ScopedEnvValue{"CMS_VALKEY_PASSWORD_FILE",
                                       (dir / "valkey_password").string()};
  const auto ca = ScopedEnvValue{"CMS_VALKEY_CA_FILE", "/cfg/valkey-ca.crt"};
  const auto cert = ScopedEnvValue{"CMS_VALKEY_CERT_FILE", "/cfg/valkey.crt"};
  const auto key = ScopedEnvValue{"CMS_VALKEY_KEY_FILE", "/cfg/valkey.key"};
  const auto server_name = ScopedEnvValue{"CMS_VALKEY_SERVER_NAME", "valkey"};
  auto config = cms::bank::load_bank_valkey_config_from_env();
  expect(config.has_value() && config->host == "valkey" && config->port == 6379 &&
             config->tls_enabled && config->tls_ca_file == "/cfg/valkey-ca.crt" &&
             config->tls_cert_file == "/cfg/valkey.crt" &&
             config->tls_key_file == "/cfg/valkey.key" &&
             config->tls_server_name == "valkey" &&
             config->password_env_name == "CMS_VALKEY_PASSWORD" &&
             config->default_ttl_seconds == 300 && config->max_entries == 2048,
         "bank cache loads TLS Valkey settings from the shared env contract");
  std::filesystem::remove_all(dir, ec);
}

void test_event_mesh_contract() {
  const auto domain = cms::bank::bank_domain_consumer_options();
  expect(domain.stream == "CMS_DOMAIN_EVENTS" && domain.durable == "domain-event-bank" &&
             domain.filter_subject == "cms.domain.>" &&
             domain.dlq_subject == "cms.dlq.domain.events" && domain.max_deliver == 10 &&
             domain.ack_wait_ns == 30'000'000'000LL,
         "bank domain consumer uses ADR 0088 durable and retry options");
  const auto control = cms::bank::bank_control_consumer_options("node-1");
  expect(control.stream == "CMS_CONTROL_EVENTS" &&
             control.durable == "service-config-watcher-bank-node-1" &&
             control.filter_subject == "cms.control.>",
         "bank control watcher uses per-instance durable name");
  expect(cms::bank::BANK_DOMAIN_DURABLE == "domain-event-bank" &&
             cms::bank::BANK_CONFIG_WATCHER_PREFIX == "service-config-watcher-bank-",
         "bank durable constants match ADR 0088");
}

void test_mathml_sanitizer() {
  const auto xss = cms::bank::render_statement_html(
      "Hello <script>alert(1)</script><style>body{color:red}</style>"
      "<iframe src=\"https://evil.example\"></iframe>"
      "<svg onload=\"alert(2)\"></svg><form action=\"/x\"></form>"
      "<input type=\"text\" onclick=\"evil()\">"
      "<p style=\"color:red\" onmouseover=\"x()\">"
      "<a href=\"javascript:alert(3)\">bad</a>"
      "<a href=\"data:text/html,hi\">bad2</a>"
      "<a href=\"vbscript:msgbox(1)\">bad3</a>"
      "<a href=\"https://example.org/doc\">ok</a></p>"
      "Inline math $x_i + \\frac{a}{b} \\le \\sqrt{n} \\times \\infty$ "
      "and block $$\\sum_{i=1}^{n} \\alpha_i \\ge 0$$.");
  expect(xss.has_value(), "render_statement_html succeeds on mixed markdown and xss");
  if (xss.has_value()) {
    expect(xss->find("<script") == std::string::npos, "script tag stripped");
    expect(xss->find("alert(1)") == std::string::npos, "script content stripped");
    expect(xss->find("<style") == std::string::npos, "style tag stripped");
    expect(xss->find("<iframe") == std::string::npos, "iframe stripped");
    expect(xss->find("<svg") == std::string::npos, "svg stripped");
    expect(xss->find("<form") == std::string::npos, "form stripped");
    expect(xss->find("<input") == std::string::npos, "input stripped");
    expect(xss->find("style=") == std::string::npos, "inline style stripped");
    expect(xss->find("onmouseover") == std::string::npos, "onmouseover stripped");
    expect(xss->find("onclick") == std::string::npos, "onclick stripped");
    expect(xss->find("javascript:") == std::string::npos, "javascript URL stripped");
    expect(xss->find("data:") == std::string::npos, "data URL stripped");
    expect(xss->find("vbscript:") == std::string::npos, "vbscript URL stripped");
    expect(xss->find("rel=\"noopener noreferrer\"") != std::string::npos, "link rel forced");
    expect(xss->find("https://example.org/doc") != std::string::npos, "https link preserved");
    expect(xss->find("<math display=\"inline\">") != std::string::npos, "inline mathml emitted");
    expect(xss->find("<math display=\"block\">") != std::string::npos, "block mathml emitted");
    expect(xss->find("<mfrac>") != std::string::npos, "frac rendered as mfrac");
    expect(xss->find("<msqrt>") != std::string::npos, "sqrt rendered as msqrt");
    expect(xss->find("<munderover>") != std::string::npos, "sum rendered as munderover");
  }

  const std::string thai = "กำหนดอาร์เรย์จำนวนเต็ม $1 \\le n \\le 200000$ และผลรวม";
  const auto thai_out = cms::bank::render_statement_html(thai);
  expect(thai_out.has_value(), "thai UTF-8 renders cleanly");
  if (thai_out.has_value()) {
    expect(thai_out->find("กำหนดอาร์เรย์จำนวนเต็ม") != std::string::npos, "thai UTF-8 preserved");
    expect(thai_out->find("และผลรวม") != std::string::npos, "trailing thai UTF-8 preserved");
  }

  std::string deep;
  for (std::size_t i = 0; i < cms::bank::MAX_HTML_NESTING_DEPTH + 4; ++i) {
    deep += "<div>";
  }
  deep += 'x';
  for (std::size_t i = 0; i < cms::bank::MAX_HTML_NESTING_DEPTH + 4; ++i) {
    deep += "</div>";
  }
  const auto deep_res = cms::bank::sanitize_html(deep);
  expect(!deep_res.has_value(), "excessive nesting rejected");
}

void test_manifest_parser_and_helpers() {
  const std::string manifest = R"({
    "id": "sum-two",
    "title": {"en": "Sum Two", "th": "ผลรวมสองعدد"},
    "topics": ["math", "implementation"],
    "difficulty": 1200,
    "limits": {"time_ms": 1000, "memory_used_mb": 128, "memory_reserved_mb": 256},
    "checker": {"kind": "token"},
    "origin": {"kind": "imported"},
    "statements": {"en": "Add $a+b$.", "th": "บวก $a+b$"},
    "examples": [{"input": "1 2\n", "output": "3\n"}],
    "starter_source": "int main() { return 0; }",
    "subtasks": [{"position": 1, "points": 100, "depends_on_positions": [], "test_count": 4}],
    "allowed_languages": ["cpp20", "python3_cpython"]
  })";
  auto parsed = cms::bank::parse_task_manifest(manifest);
  expect(parsed.has_value(), "manifest parser accepts a valid content manifest");
  if (parsed.has_value()) {
    expect(parsed->task_id == "sum-two" && parsed->title_en == "Sum Two" &&
               parsed->title_th == "ผลรวมสองعدد",
           "manifest parses ASCII and Thai titles");
    expect(parsed->difficulty == 1200 && parsed->time_limit_ms == 1000 &&
               parsed->memory_used_limit_mb == 128 && parsed->memory_reserved_limit_mb == 256,
           "manifest parses limits");
    expect(parsed->topic_ids.size() == 2 && parsed->examples.size() == 1 &&
               parsed->examples[0].output == "3\n" &&
               parsed->statement_en_markdown == "Add $a+b$.",
           "manifest parses topics, statements and examples");
    expect(parsed->starter_source == "int main() { return 0; }" &&
               parsed->allowed_languages.size() == 2,
           "manifest parses starter source and languages");
    const auto examples_json = cms::bank::encode_examples_json(parsed->examples);
    auto examples_round = cms::bank::parse_examples_json(examples_json);
    expect(examples_round.has_value() && examples_round->size() == 1 &&
               (*examples_round)[0].input == "1 2\n",
           "examples JSON round-trips");
  }
  const cms::bank::ManifestSubtask subtask{.position = 1,
                                           .points = 100,
                                           .depends_on_positions = {0},
                                           .test_count = 3};
  const std::vector<cms::bank::ManifestSubtask> subtasks{subtask};
  const auto subtasks_json = cms::bank::encode_subtasks_json(subtasks);
  auto subtasks_round = cms::bank::parse_subtasks_json(subtasks_json);
  expect(subtasks_round.has_value() && subtasks_round->size() == 1 &&
             (*subtasks_round)[0].test_count == 3,
         "subtasks JSON round-trips");
  expect(!cms::bank::parse_task_manifest("{").has_value(), "malformed manifest rejected");
  expect(!cms::bank::parse_task_manifest(R"({"id":"x"})").has_value(),
         "manifest missing required keys rejected");
  expect(cms::bank::task_difficulty_label(1200) == "easy" &&
             cms::bank::task_difficulty_label(1900) == "medium" &&
             cms::bank::task_difficulty_label(2600) == "hard",
         "difficulty labels map numeric bands");
  const std::vector<std::string> languages{"cpp20", "cpp23", "c17", "python3_cpython",
                                           "cpp", "cpp17", "python", "java", "rust"};
  const auto tokens = cms::bank::language_tokens(languages);
  const std::vector<std::string> expected_tokens{"cpp20", "cpp23", "c17", "python3_cpython",
                                                 "cpp17", "java_lts", "rust"};
  expect(tokens == expected_tokens,
         "language tokens preserve exact variants and canonicalize legacy aliases");
  expect(cms::bank::canonical_language_token("C17") == "c17" &&
             cms::bank::canonical_language_token("c") == "c17" &&
             cms::bank::canonical_language_token("cpp") == "cpp17" &&
             cms::bank::canonical_language_token("cpp23") == "cpp23" &&
             cms::bank::canonical_language_token("python") == "python3_cpython" &&
             cms::bank::canonical_language_token("python3_pypy") == "python3_pypy" &&
             cms::bank::canonical_language_token("java") == "java_lts" &&
             cms::bank::canonical_language_token("cobol").empty(),
         "canonical language tokens map each alias to one exact token");
  expect(cms::bank::is_valid_locale_tag("en") && cms::bank::is_valid_locale_tag("th") &&
             cms::bank::is_valid_locale_tag("fr") && cms::bank::is_valid_locale_tag("th-TH") &&
             cms::bank::is_valid_locale_tag("es-419") &&
             cms::bank::is_valid_locale_tag("pt-BR") &&
             !cms::bank::is_valid_locale_tag("") &&
             !cms::bank::is_valid_locale_tag("a") &&
             !cms::bank::is_valid_locale_tag("EN") &&
             !cms::bank::is_valid_locale_tag("en_US") &&
             !cms::bank::is_valid_locale_tag("en-"),
         "is_valid_locale_tag accepts BCP-47 tags and rejects malformed inputs");
}

void test_glicko2_reference_vector() {
  const cms::bank::GlickoRating player{
      .rating = 1500.0,
      .rating_deviation = 200.0,
      .volatility = 0.06,
      .sample_count = 0,
      .updated_at = "",
  };
  const std::vector<cms::bank::GlickoOutcome> outcomes{
      {.opponent_rating = 1400.0, .opponent_rd = 30.0, .score = 1.0},
      {.opponent_rating = 1550.0, .opponent_rd = 100.0, .score = 0.0},
      {.opponent_rating = 1700.0, .opponent_rd = 300.0, .score = 0.0},
  };
  const auto updated = cms::bank::update_glicko2(player, outcomes, 0.5);
  expect(updated.has_value(), "Mark Glickman reference vector succeeds");
  if (updated.has_value()) {
    expect(std::abs(updated->rating - 1464.06) < 0.05, "Glicko-2 r' matches 1464.06");
    expect(std::abs(updated->rating_deviation - 151.52) < 0.05, "Glicko-2 RD' matches 151.52");
    expect(std::abs(updated->volatility - 0.05999) < 0.0001, "Glicko-2 sigma' matches 0.05999");
    expect(updated->sample_count == 3, "Glicko-2 sample count incremented");
  }

  cms::bank::GlickoRating bad_nan = player;
  bad_nan.rating = std::numeric_limits<double>::quiet_NaN();
  expect(!cms::bank::update_glicko2(bad_nan, outcomes).has_value(), "NaN rating rejected");

  cms::bank::GlickoRating bad_inf = player;
  bad_inf.rating_deviation = std::numeric_limits<double>::infinity();
  expect(!cms::bank::update_glicko2(bad_inf, outcomes).has_value(), "Inf RD rejected");
}

void test_flow_recommender_and_authz() {
  const cms::bank::GlickoRating overall{.rating = 1300.0,
                                       .rating_deviation = 120.0,
                                       .volatility = 0.06,
                                       .sample_count = 5,
                                       .updated_at = ""};
  const std::vector<cms::bank::TopicMastery> topics{
      {.topic_id = "dp",
       .rating = {.rating = 1050.0,
                  .rating_deviation = 150.0,
                  .volatility = 0.06,
                  .sample_count = 0,
                  .updated_at = ""}},
      {.topic_id = "greedy",
       .rating = {.rating = 1450.0,
                  .rating_deviation = 150.0,
                  .volatility = 0.06,
                  .sample_count = 0,
                  .updated_at = ""}},
  };
  const std::vector<std::string> stage_topics{"dp", "greedy"};
  const std::vector<cms::bank::FlowCandidate> candidates{
      {.task_id = "solved-dp",
       .task_version = 1,
       .title_en = "Solved DP",
       .title_th = "Solved DP",
       .difficulty = 1200,
       .topic_ids = {"dp"},
       .task_kind = "batch",
       .ownership_mode = "platform_managed",
       .status = "published",
       .certification_outcome = "verified",
       .points = 100},
      {.task_id = "dp-flow",
       .task_version = 1,
       .title_en = "DP Flow",
       .title_th = "DP Flow",
       .difficulty = 1200,
       .topic_ids = {"dp"},
       .task_kind = "batch",
       .ownership_mode = "platform_managed",
       .status = "published",
       .certification_outcome = "verified",
       .points = 100},
      {.task_id = "greedy-flow",
       .task_version = 1,
       .title_en = "Greedy Flow",
       .title_th = "Greedy Flow",
       .difficulty = 1200,
       .topic_ids = {"greedy"},
       .task_kind = "batch",
       .ownership_mode = "platform_managed",
       .status = "published",
       .certification_outcome = "verified",
       .points = 100},
      {.task_id = "dp-hard",
       .task_version = 1,
       .title_en = "DP Hard",
       .title_th = "DP Hard",
       .difficulty = 2200,
       .topic_ids = {"dp"},
       .task_kind = "batch",
       .ownership_mode = "platform_managed",
       .status = "published",
       .certification_outcome = "verified",
       .points = 100},
  };
  const std::vector<std::string> solved{"solved-dp"};
  const auto recs = cms::bank::rank_flow_zone_candidates(
      overall, topics, stage_topics, candidates, solved, 0.60, 0.75, 5);
  expect(recs.has_value(), "rank_flow_zone_candidates succeeds");
  if (recs.has_value()) {
    expect(recs->size() == 3, "solved task excluded");
    expect((*recs)[0].task.task_id == "dp-flow", "weakest topic in flow zone ranked first");
    expect((*recs)[0].focus_topic_id == "dp", "focus topic is dp");
    expect((*recs)[0].predicted_solve_probability >= 0.60 &&
               (*recs)[0].predicted_solve_probability <= 0.75,
           "top recommendation inside [0.60, 0.75]");
  }

  cms::authz::ActorContext learner;
  learner.principal_id = "01950000-0000-7000-8000-000000000001";
  learner.kind = cms::authz::ActorKind::learner;
  learner.effective_caps.grant(cms::authz::Capability::content_publish);
  expect(!cms::authz::can_certify_task(learner), "learner cannot certify tasks");

  cms::authz::ActorContext other_svc;
  other_svc.principal_id = "01950000-0000-7000-8000-000000000002";
  other_svc.kind = cms::authz::ActorKind::service;
  other_svc.service_name = "classroom";
  other_svc.effective_caps.grant(cms::authz::Capability::content_publish);
  expect(!cms::authz::can_certify_task(other_svc), "non-judge/generator service cannot certify");

  cms::authz::ActorContext judge;
  judge.principal_id = "01950000-0000-7000-8000-000000000003";
  judge.kind = cms::authz::ActorKind::service;
  judge.service_name = "judge";
  judge.effective_caps.grant(cms::authz::Capability::content_publish);
  expect(cms::authz::can_certify_task(judge), "judge service can certify");
}

void run_live_tests(const char* dsn) {
  cms::db::PoolConfig cfg;
  cfg.dsn = dsn;
  cfg.min_connections = 1;
  cfg.max_connections = 2;
  cfg.acquire_timeout_ms = 5000;
  cfg.statement_timeout_ms = 5000;
  auto pool = cms::db::PgPool::create(cfg);
  expect(pool.has_value(), "live PG pool created");
  if (!pool.has_value()) {
    return;
  }

  cms::bank::TaskBankService bank{*pool};

  cms::authz::ActorContext author;
  author.principal_id = "01950000-0000-7000-8000-000000000010";
  author.kind = cms::authz::ActorKind::admin;
  author.effective_caps.grant(cms::authz::Capability::content_read);
  author.effective_caps.grant(cms::authz::Capability::content_write);
  author.effective_caps.grant(cms::authz::Capability::content_publish);

  cms::authz::ActorContext judge;
  judge.principal_id = "01950000-0000-7000-8000-000000000020";
  judge.kind = cms::authz::ActorKind::service;
  judge.service_name = "judge";
  judge.effective_caps.grant(cms::authz::Capability::content_read);
  judge.effective_caps.grant(cms::authz::Capability::content_publish);

  cms::authz::ActorContext learner;
  learner.principal_id = "01950000-0000-7000-8000-000000000030";
  learner.kind = cms::authz::ActorKind::learner;
  learner.org_memberships = {"org-1"};
  learner.classroom_memberships = {"class-1"};
  learner.effective_caps.grant(cms::authz::Capability::content_read);
  expect(bank.upsert_topic(author, {"dp", "Dynamic programming", "การโปรแกรมพลวัต"}).has_value(),
         "upsert_topic dp");
  expect(bank.upsert_topic(author, {"prefix-sums", "Prefix sums", "ผลรวมสะสม"}).has_value(),
         "upsert_topic prefix-sums");
  expect(bank.upsert_track(author, {"t-usaco", "USACO ladder", "เส้นทางแบบ USACO", 1, {}}).has_value(),
         "upsert_track t-usaco");
  expect(bank.upsert_track_stage(
                 author, {"st-silver", "t-usaco", "Silver", "เงิน", {"dp", "prefix-sums"}, 800, 1600, 1})
             .has_value(),
         "upsert_track_stage st-silver");

  const auto tracks = bank.list_tracks();
  expect(tracks.has_value() && !tracks->empty() && !tracks->front().stages.empty(),
         "list_tracks returns seeded track and stage");

  const std::string hash_a(64, 'a');
  const std::string hash_b(64, 'b');
  const std::string hash_c(64, 'c');


  cms::bank::ImportGitTaskInput git_in{
      .idempotency_key = "git-import-1",
      .task_id = "git-task",
      .git_commit_sha = "0123456789abcdef",
      .title_en = "Git Task",
      .title_th = "โจทย์กิต",
      .difficulty = 1100,
      .topic_ids = {"dp"},
      .time_limit_ms = 1000,
      .memory_used_limit_mb = 128,
      .memory_reserved_limit_mb = 256,
      .points = 100,
      .allowed_languages = {"cpp20"},
      .subtasks_json = "[]",
      .statement_en_markdown = "Compute $n^2$ <script>bad()</script>",
      .statement_th_markdown = "จงคำนวณ $n^2$",
      .examples_json = R"([{"input":"2\n","output":"4\n"}])",
      .starter_source = "long long n;",
      .archive_bucket = "tasks",
      .archive_key = "git-task/1.tar.zst",
      .archive_sha256 = hash_a,
      .archive_size_bytes = 1024,
      .content_hash_sha256 = hash_a,
  };
  const auto imp1 = bank.import_git_task(author, git_in);
  expect(imp1.has_value() && imp1->task_version == 1 && !imp1->unchanged, "initial git import v1");
  auto git_in_second = git_in;
  git_in_second.idempotency_key = "git-import-2";
  const auto imp2 = bank.import_git_task(author, git_in_second);
  expect(imp2.has_value() && imp2->task_version == 1 && imp2->unchanged,
         "duplicate git import returns unchanged=true");
  const auto imp3 = bank.import_git_task(author, git_in);
  expect(imp3.has_value() && imp3->task_version == 1 && !imp3->unchanged,
         "import idempotency key replays the stored version");
  auto imp_conflict = git_in;
  imp_conflict.title_en = "Different payload";
  const auto imp4 = bank.import_git_task(author, imp_conflict);
  expect(!imp4.has_value() && imp4.error().code == cms::ErrorCode::conflict,
         "import idempotency key rejects a different payload");

  cms::bank::DraftRevisionInput draft_in{
      .idempotency_key = "draft-1",
      .task_id = "plat-task",
      .title_en = "Platform Task",
      .title_th = "โจทย์แพลตฟอร์ม",
      .difficulty = 1100,
      .topic_ids = {"prefix-sums"},
      .time_limit_ms = 1000,
      .memory_used_limit_mb = 128,
      .memory_reserved_limit_mb = 256,
      .points = 100,
      .allowed_languages = {"cpp20"},
      .subtasks_json = "[]",
      .statement_en_markdown = "Sum $a_i$ <p style=\"color:red\">ok</p>",
      .statement_th_markdown = "ผลรวม $a_i$",
      .examples_json = R"([{"input":"1 2\n","output":"3\n"}])",
      .starter_source = "int main() { return 0; }",
      .archive_bucket = "tasks",
      .archive_key = "plat-task/1.tar.zst",
      .archive_sha256 = hash_b,
      .archive_size_bytes = 2048,
      .content_hash_sha256 = hash_b,
      .translations = {},
  };
  const auto draft = bank.upsert_draft_revision(author, draft_in);
  expect(draft.has_value() && draft->ownership_mode == "platform_managed" &&
             draft->statement_en_html.find("style=") == std::string::npos &&
             draft->starter_source == "int main() { return 0; }" &&
             draft->examples_json.find("1 2") != std::string::npos &&
             draft->archive_size_bytes == 2048,
         "platform_managed draft sanitized");
  cms::bank::DraftRevisionInput zero_size_draft = draft_in;
  zero_size_draft.task_id = "zero-size-task";
  zero_size_draft.archive_size_bytes = 0;
  zero_size_draft.idempotency_key = "draft-zero-size";
  const auto zero_size = bank.upsert_draft_revision(author, zero_size_draft);
  expect(!zero_size.has_value() &&
             zero_size.error().code == cms::ErrorCode::invalid_argument,
         "draft revision with archive_ref.size_bytes = 0 is rejected");
  cms::bank::DraftRevisionInput unknown_language_draft = draft_in;
  unknown_language_draft.task_id = "unknown-language-task";
  unknown_language_draft.allowed_languages = {"cobol"};
  unknown_language_draft.idempotency_key = "draft-unknown-language";
  const auto unknown_language = bank.upsert_draft_revision(author, unknown_language_draft);
  expect(!unknown_language.has_value() &&
             unknown_language.error().code == cms::ErrorCode::invalid_argument,
         "draft revision with an unknown allowed language is rejected");
  const auto draft_replay = bank.upsert_draft_revision(author, draft_in);
  expect(draft_replay.has_value() && draft_replay->task_version == draft->task_version,
         "draft idempotency key replays the stored revision");

  cms::bank::ImportGitTaskInput overwrite_in = git_in;
  overwrite_in.task_id = "plat-task";
  overwrite_in.content_hash_sha256 = hash_c;
  expect(!bank.import_git_task(author, overwrite_in).has_value(),
         "git import refuses to overwrite platform_managed task");

  expect(!bank.record_certification(author, {"plat-task", 1, "verified", "c1", "r1", "[\"ok\"]", "{}"})
              .has_value(),
         "non-judge actor rejected by record_certification");
  expect(!bank.publish_task(author, "plat-task", 1).has_value(),
         "DB trigger blocks publish without verified certificate");

  const auto cert =
      bank.record_certification(judge, {"plat-task", 1, "verified", "c1", "run-1", "[\"examples\"]",
                                        "{}", "cert-1"});
  expect(cert.has_value() && cert->outcome == "verified", "judge recorded verified certification");
  const auto cert_replay = bank.record_certification(
      judge, {"plat-task", 1, "verified", "c1", "run-1", "[\"examples\"]", "{}", "cert-1"});
  expect(cert_replay.has_value() && cert_replay->certification_id == cert->certification_id,
         "certification idempotency key replays the stored record");
  const auto appr = bank.approve_task(author, "plat-task", 1, "approve-1");
  expect(appr.has_value() && appr->approved, "author approved task");
  const auto appr_replay = bank.approve_task(author, "plat-task", 1, "approve-1");
  expect(appr_replay.has_value() && appr_replay->approved_at == appr->approved_at,
         "approve idempotency key replays the approval timestamp");
  const auto pub =
      bank.publish_task(author, "plat-task", 1, "req-pub-1", "00-11-22-01", "publish-1");
  expect(pub.has_value() && pub->status == "published" && !pub->outbox_event_id.empty(),
         "publish succeeded and enqueued outbox event");
  const auto pub_replay =
      bank.publish_task(author, "plat-task", 1, "req-pub-1", "00-11-22-01", "publish-1");
  expect(pub_replay.has_value() && pub_replay->published_at == pub->published_at,
         "publish idempotency key replays the stored event");

  auto conn = (*pool)->acquire();
  expect(conn.has_value(), "acquire conn for verification queries");
  if (conn.has_value()) {
    const auto outbox = conn->exec(
        "SELECT subject, payload_proto_type FROM outbox_events"
        " WHERE subject = 'cms.domain.bank.task_published'");
    expect(outbox.has_value() && outbox->row_count() == 1 &&
               outbox->text(0, 1) == "cms.v1.TaskPublishedEvent",
           "outbox holds cms.domain.bank.task_published row");
    const auto mutate = conn->exec(
        "UPDATE task_revisions SET title_en = 'Tampered'"
        " WHERE task_id = 'plat-task' AND task_version = 1");
    expect(!mutate.has_value(), "post-publish snapshot mutation blocked by DB trigger");
    const auto tr_insert = conn->exec(
        "INSERT INTO task_revision_translations (task_id, task_version, locale_tag, title, statement_html)"
        " VALUES ('plat-task', 1, 'fr', 'Tache', '<p>hi</p>')");
    expect(!tr_insert.has_value(),
           "post-publish translation INSERT blocked by DB trigger");
    const auto tr_update = conn->exec(
        "UPDATE task_revision_translations SET title = 'Tampered'"
        " WHERE task_id = 'plat-task' AND task_version = 1 AND locale_tag = 'en'");
    expect(!tr_update.has_value(),
           "post-publish translation UPDATE blocked by DB trigger");
    const auto tr_delete = conn->exec(
        "DELETE FROM task_revision_translations"
        " WHERE task_id = 'plat-task' AND task_version = 1 AND locale_tag = 'en'");
    expect(!tr_delete.has_value(),
           "translation DELETE blocked for cms_bank_app and published snapshots");
  }

  cms::bank::DraftRevisionInput multi_locale_draft = draft_in;
  multi_locale_draft.task_id = "multi-locale-task";
  multi_locale_draft.idempotency_key = "draft-multi-locale-1";
  multi_locale_draft.title_en.clear();
  multi_locale_draft.title_th.clear();
  multi_locale_draft.statement_en_markdown.clear();
  multi_locale_draft.statement_th_markdown.clear();
  multi_locale_draft.translations = {
      {.locale_tag = "en", .title = "Multi Task", .statement_markdown = "Given $n$."},
      {.locale_tag = "th", .title = "โจทย์หลายภาษา", .statement_markdown = "กำหนด $n$"},
      {.locale_tag = "fr", .title = "Tache multiple", .statement_markdown = "Soit $n$."},
  };
  const auto multi_rev = bank.upsert_draft_revision(author, multi_locale_draft);
  expect(multi_rev.has_value() && multi_rev->translations.size() == 3 &&
             multi_rev->title_en == "Multi Task",
         "upsert_draft_revision stores normalized EN/TH/FR translations and backfills title_en");
  expect(bank.set_visibility_grant(author, {"multi-locale-task", "public", "", true}).has_value(),
         "public grant for multi-locale task");
  const auto multi_loaded = bank.get_task(author, "multi-locale-task", 1);
  expect(multi_loaded.has_value() && multi_loaded->translations.size() == 3,
         "get_task loads all 3 normalized translations");
  cms::bank::ListVisibleTasksFilter fr_search;
  fr_search.search = "Tache multiple";
  const auto fr_page = bank.list_visible_tasks_page(author, fr_search);
  expect(fr_page.has_value() && fr_page->tasks.size() == 1 &&
             fr_page->tasks[0].titles.contains("fr") &&
             fr_page->tasks[0].titles.at("fr") == "Tache multiple",
         "list_visible_tasks_page searches normalized titles and returns TaskSummary.titles map");
  cms::bank::DraftRevisionInput bad_locale_draft = multi_locale_draft;
  bad_locale_draft.idempotency_key = "draft-bad-locale";
  bad_locale_draft.translations = {
      {.locale_tag = "BAD_LOCALE", .title = "Bad", .statement_markdown = "x"},
  };
  const auto bad_locale = bank.upsert_draft_revision(author, bad_locale_draft);
  expect(!bad_locale.has_value() && bad_locale.error().code == cms::ErrorCode::invalid_argument,
         "upsert_draft_revision rejects malformed BCP-47 locale_tag");
  cms::bank::DraftRevisionInput dup_locale_draft = multi_locale_draft;
  dup_locale_draft.idempotency_key = "draft-dup-locale";
  dup_locale_draft.translations = {
      {.locale_tag = "fr", .title = "One", .statement_markdown = "a"},
      {.locale_tag = "fr", .title = "Two", .statement_markdown = "b"},
  };
  const auto dup_locale = bank.upsert_draft_revision(author, dup_locale_draft);
  expect(!dup_locale.has_value() && dup_locale.error().code == cms::ErrorCode::invalid_argument,
         "upsert_draft_revision rejects duplicate locale_tag");

  expect(!bank.get_task(learner, "plat-task", 1).has_value(),
         "ungranted task denied for learner");
  const auto empty_list = bank.list_visible_tasks(learner);
  expect(empty_list.has_value() && empty_list->empty(), "ungranted task hidden from listing");

  const auto grant =
      bank.set_visibility_grant(author, {"plat-task", "classroom", "class-1", true, "grant-1"});
  expect(grant.has_value(), "classroom allow grant created");
  const auto grant_replay =
      bank.set_visibility_grant(author, {"plat-task", "classroom", "class-1", true, "grant-1"});
  expect(grant_replay.has_value() && *grant_replay == *grant,
         "classroom allow grant created");
  const auto visible = bank.list_visible_tasks(learner);
  expect(visible.has_value() && visible->size() == 1 && (*visible)[0].task_id == "plat-task",
         "granted task visible to classroom learner");

  expect(bank.set_visibility_grant(author, {"plat-task", "principal", learner.principal_id, false})
             .has_value(),
         "explicit principal deny created");
  const auto denied_after = bank.check_task_access(learner, "plat-task");
  expect(denied_after.has_value() && !denied_after->allowed, "explicit deny overrides allow");

  expect(bank.set_visibility_grant(author, {"plat-task", "principal", learner.principal_id, true})
             .has_value(),
         "re-allow learner for recommender check");

  cms::authz::ActorContext submission;
  submission.principal_id = "01950000-0000-7000-8000-000000000050";
  submission.kind = cms::authz::ActorKind::service;
  submission.service_name = "submission";
  submission.effective_caps.grant(cms::authz::Capability::content_write);
  const auto outcome = cms::bank::record_outcome_for_mastery(
      submission, **pool, {
                  .idempotency_key = "idem-1",
                  .caller_service = "submission",
                  .principal_id = learner.principal_id,
                  .task_id = "plat-task",
                  .task_version = 1,
                  .normalized_score = 1.0,
              });
  expect(outcome.has_value() && !outcome->replayed && outcome->updated_overall.sample_count == 1 &&
             outcome->updated_topics.size() == 1,
         "record_outcome_for_mastery updated overall and topic ratings");
  const auto replay = cms::bank::record_outcome_for_mastery(
      submission, **pool, {
                  .idempotency_key = "idem-1",
                  .caller_service = "submission",
                  .principal_id = learner.principal_id,
                  .task_id = "plat-task",
                  .task_version = 1,
                  .normalized_score = 1.0,
              });
  expect(replay.has_value() && replay->replayed, "idempotency key replayed mastery update");
  const auto mismatch_outcome = cms::bank::record_outcome_for_mastery(
      submission, **pool, {
                  .idempotency_key = "idem-1",
                  .caller_service = "submission",
                  .principal_id = learner.principal_id,
                  .task_id = "plat-task",
                  .task_version = 1,
                  .normalized_score = 0.0,
              });
  expect(!mismatch_outcome.has_value() && mismatch_outcome.error().code == cms::ErrorCode::conflict,
         "idempotency key reused with a different payload is rejected");

  cms::bank::ListVisibleTasksFilter page_filter;
  page_filter.search = "plat";
  page_filter.principal_id = learner.principal_id;
  page_filter.page_size = 10;
  const auto page = bank.list_visible_tasks_page(learner, page_filter);
  expect(page.has_value() && page->tasks.size() == 1 && page->total == 1 &&
             page->tasks[0].task_id == "plat-task" && page->tasks[0].is_solved,
         "list_visible_tasks_page returns search hits, total and solved marker");
  cms::bank::ListVisibleTasksFilter unsolved_filter;
  unsolved_filter.principal_id = "01950000-0000-7000-8000-000000000031";
  const auto unsolved_page = bank.list_visible_tasks_page(learner, unsolved_filter);
  expect(unsolved_page.has_value() && !unsolved_page->tasks.empty() &&
             !unsolved_page->tasks[0].is_solved,
         "list_visible_tasks_page leaves is_solved false for other principals");

  cms::bank::RecommendTasksRequest rec_req;
  rec_req.principal_id = learner.principal_id;
  rec_req.track_id = "t-usaco";
  rec_req.stage_id = "st-silver";
  rec_req.limit = 5;
  const auto recs = cms::bank::recommend_next_tasks(**pool, learner, rec_req);
  expect(recs.has_value() && recs->size() == 1 && (*recs)[0].task.task_id == "plat-task",
         "live recommend_next_tasks returned visible published task");

  const std::vector<std::string> foreign_class{"other-class"};
  const auto denied_for_learner = bank.check_task_access(learner, "plat-task", foreign_class);
  expect(!denied_for_learner.has_value() &&
             denied_for_learner.error().code == cms::ErrorCode::permission_denied,
         "caller classroom id outside actor membership is rejected");
  cms::authz::ActorContext mismatch = learner;
  mismatch.principal_id = "01950000-0000-7000-8000-000000000031";
  expect(!cms::bank::recommend_next_tasks(**pool, mismatch, rec_req).has_value(),
         "recommend_next_tasks rejects principal mismatch for non-service actor");

  cms::authz::ActorContext service_reader;
  service_reader.principal_id = "01950000-0000-7000-8000-000000000040";
  service_reader.kind = cms::authz::ActorKind::service;
  service_reader.service_name = "classroom";
  service_reader.effective_caps.grant(cms::authz::Capability::content_read);
  expect(bank.set_visibility_grant(author, {"plat-task", "principal", service_reader.principal_id, false})
             .has_value(),
         "explicit deny for service principal created");
  const auto service_denied = bank.check_task_access(service_reader, "plat-task");
  expect(service_denied.has_value() && !service_denied->allowed,
         "explicit deny overrides service content:read");

  cms::bank::DraftRevisionInput draft2 = draft_in;
  draft2.task_id = "plat-task";
  draft2.content_hash_sha256 = hash_c;
  draft2.idempotency_key = "draft-2";
  const auto newer_draft = bank.upsert_draft_revision(author, draft2);
  expect(newer_draft.has_value() && newer_draft->task_version == 2,
         "newer draft revision created for published task");
  const auto learner_latest = bank.get_task(learner, "plat-task");
  expect(learner_latest.has_value() && learner_latest->task_version == 1 &&
             learner_latest->status == "published",
         "learner still sees published revision 1 when revision 2 is a draft");
  expect(bank.set_visibility_grant(author, {"plat-task", "public", "", true}).has_value(),
         "public grant for author preview check");
  const auto author_latest = bank.get_task(author, "plat-task");
  expect(author_latest.has_value() && author_latest->task_version == 2,
         "author with content:write previews latest draft revision");

  expect(bank.set_visibility_grant(author, {"plat-task", "principal", learner.principal_id, false})
             .has_value(),
         "re-deny learner before account close");
  cms::authz::ActorContext eraser;
  eraser.principal_id = "01950000-0000-7000-8000-000000000060";
  eraser.kind = cms::authz::ActorKind::service;
  eraser.service_name = "identity";
  eraser.effective_caps.grant(cms::authz::Capability::user_write);
  expect(!cms::bank::handle_account_closed(learner, **pool, learner.principal_id).has_value(),
         "learner cannot erase mastery");
  expect(cms::bank::handle_account_closed(eraser, **pool, learner.principal_id).has_value(),
         "account_closed deletes mastery ratings");
  const auto after_close = cms::bank::get_mastery_profile(learner, **pool, learner.principal_id);
  expect(after_close.has_value() && after_close->overall.sample_count == 0 &&
             after_close->topics.empty(),
         "mastery profile empty after account_closed");
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::cerr << "FAIL: sodium_init failed\n";
    return 1;
  }
  test_cache_config_env();
  test_event_mesh_contract();
  test_mathml_sanitizer();
  test_manifest_parser_and_helpers();
  test_glicko2_reference_vector();
  test_flow_recommender_and_authz();

  const char* dsn = std::getenv("CMS_WAVE3_BANK_DSN");
  if (dsn != nullptr && dsn[0] != '\0') {
    run_live_tests(dsn);
  } else {
    std::cout << "bank_test: live PG tests skipped (CMS_WAVE3_BANK_DSN not set)\n";
  }

  if (g_failures > 0) {
    std::cerr << "bank_test: " << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "bank_test: PASS\n";
  return 0;
}
