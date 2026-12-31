#include <cms/gateway/fakes.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/html.hpp>

namespace cms::gateway {
namespace {

template <class T>
Task<Result<T>> ready(T value) {
  co_return Result<T>{std::move(value)};
}

template <class T>
Task<Result<T>> failed(ErrorCode code, std::string message) {
  co_return std::unexpected(Error::make(code, std::move(message)));
}

constexpr std::string_view LEARNER_ID = "01950000-0000-7000-8000-000000000001";
constexpr std::string_view TEACHER_ID = "01950000-0000-7000-8000-000000000002";
constexpr std::string_view ADMIN_ID = "01950000-0000-7000-8000-000000000009";

SessionActor make_actor(std::string principal_id, ActorKind kind, const std::string& session_token) {
  SessionActor actor;
  actor.principal_id = std::move(principal_id);
  actor.display_name = kind == ActorKind::admin   ? "Test Admin"
                       : kind == ActorKind::teacher ? "Test Teacher"
                                                    : "Test Learner";
  actor.kind = kind;
  actor.locale = "en";
  actor.csrf_token = "csrf-test-token";
  actor.session_token = session_token;
  actor.stable_session_id = "session:" + session_token;
  actor.session_id = "session:" + session_token;
  actor.has_step_up = false;
  return actor;
}

std::string default_principal(ActorKind kind) {
  if (kind == ActorKind::admin) {
    return std::string(ADMIN_ID);
  }
  if (kind == ActorKind::teacher) {
    return std::string(TEACHER_ID);
  }
  return std::string(LEARNER_ID);
}

TaskDetail default_task_detail() {
  TaskDetail detail;
  detail.slug = "two-sum";
  detail.title = "Two Sum";
  detail.locale = "en";
  detail.statement_html =
      "<p>Given an array of integers, find the two indices that add up to the target.</p>"
      "<math display=\"block\"><mrow><mi>n</mi><mo>&#x2264;</mo><mn>200000</mn></mrow></math>";
  detail.time_limit_ms = 2000;
  detail.memory_limit_kb = 262144;
  detail.starter_source = "int main() {\n    return 0;\n}\n";
  detail.languages = {"cpp", "python", "java", "rust"};
  detail.examples = {ExampleCase{"4 9\n2 7 11 15\n", "0 1\n"}};
  detail.difficulty = "easy";
  detail.rating = 1200;
  return detail;
}

bool is_allowed_language(std::string_view language) {
  return language == "cpp" || language == "python" || language == "java" ||
         language == "rust";
}

std::string request_fingerprint(std::string_view task_slug, std::string_view language,
                                std::string_view source) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const char character : source) {
    hash ^= static_cast<unsigned char>(character);
    hash *= 1099511628211ULL;
  }
  return std::string(task_slug) + "\n" + std::string(language) + "\n" +
         std::to_string(hash);
}

}  // namespace

class FakeBackend::Auth : public AuthClient {
 public:
  Auth() = default;

  void sign_in(ActorKind kind, const std::string& session_token) {
    sign_in_as(default_principal(kind), kind, session_token);
  }

  void sign_in_as(std::string principal_id, ActorKind kind, const std::string& session_token) {
    std::lock_guard<std::mutex> lock(mutex_);
    default_token_ = session_token;
    SessionActor actor = make_actor(std::move(principal_id), kind, session_token);
    actor.csrf_token = csrf_override_;
    sessions_[session_token] = std::move(actor);
  }

  void set_session_rotation(std::string old_token, std::string rotated_token) {
    std::lock_guard<std::mutex> lock(mutex_);
    rotation_from_ = std::move(old_token);
    rotation_to_ = std::move(rotated_token);
  }

  void set_empty_step_up_token(bool empty) {
    std::lock_guard<std::mutex> lock(mutex_);
    empty_step_up_token_ = empty;
  }

  void accept_api_token(std::string token) {
    std::lock_guard<std::mutex> lock(mutex_);
    api_token_ = std::move(token);
    api_token_ok_ = true;
  }

  void set_locale(const std::string& locale) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [token, actor] : sessions_) {
      static_cast<void>(token);
      actor.locale = locale;
    }
  }

  void set_csrf_token(const std::string& csrf_token) {
    std::lock_guard<std::mutex> lock(mutex_);
    csrf_override_ = csrf_token;
    for (auto& [token, actor] : sessions_) {
      static_cast<void>(token);
      actor.csrf_token = csrf_token;
    }
  }

  Task<Result<SessionActor>> verify_session(std::string_view session_token,
                                            const RequestContext&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(std::string(session_token));
    if (it == sessions_.end()) {
      return failed<SessionActor>(ErrorCode::permission_denied, "invalid session");
    }
    if (!rotation_from_.empty() && session_token == rotation_from_ &&
        !rotation_to_.empty()) {
      SessionActor rotated = it->second;
      rotated.session_token = rotation_to_;
      rotated.stable_session_id = it->second.stable_session_id;
      sessions_[rotation_to_] = rotated;
      return ready(rotated);
    }
    SessionActor actor = it->second;
    actor.session_token = std::string(session_token);
    return ready(actor);
  }

  Task<Result<SessionActor>> verify_api_token(std::string_view bearer_token) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!api_token_ok_ || bearer_token != api_token_) {
      return failed<SessionActor>(ErrorCode::permission_denied, "invalid API token");
    }
    const auto it = sessions_.find(default_token_);
    if (it == sessions_.end()) {
      return failed<SessionActor>(ErrorCode::permission_denied, "invalid API token");
    }
    SessionActor actor = it->second;
    actor.session_token = std::string(bearer_token);
    actor.stable_session_id = "api:" + std::string(bearer_token);
    actor.credential_id = std::string(bearer_token);
    actor.has_step_up = false;
    return ready(actor);
  }

  Task<Result<AuthOutcome>> password_sign_in(std::string_view email,
                                             std::string_view password,
                                             const RequestContext&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    AuthOutcome outcome;
    if (email.empty() || password.empty()) {
      outcome.error = "Sign-in failed";
      return ready(outcome);
    }
    if (email == "totp@example.org" && password == "totp-pass") {
      outcome.requires_totp = true;
      outcome.challenge_id = "challenge-1";
      return ready(outcome);
    }
    const ActorKind kind = email == "admin@example.org"    ? ActorKind::admin
                           : email == "teacher@example.org" ? ActorKind::teacher
                                                            : ActorKind::learner;
    const std::string_view expected = kind == ActorKind::admin    ? "admin-pass"
                                      : kind == ActorKind::teacher ? "teacher-pass"
                                                                   : "learner-pass";
    if (password != expected) {
      outcome.error = "Sign-in failed";
      return ready(outcome);
    }
    outcome.authenticated = true;
    outcome.actor = make_actor(default_principal(kind), kind, "test-session");
    sessions_["test-session"] = outcome.actor;
    default_token_ = "test-session";
    return ready(outcome);
  }

  Task<Result<AuthOutcome>> verify_totp(std::string_view challenge_id,
                                        std::string_view code,
                                        const RequestContext&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    AuthOutcome outcome;
    if (challenge_id == "challenge-1" && code == "123456") {
      outcome.authenticated = true;
      outcome.actor = make_actor(std::string(LEARNER_ID), ActorKind::learner, "test-session");
      sessions_["test-session"] = outcome.actor;
      default_token_ = "test-session";
      return ready(outcome);
    }
    outcome.error = "Verification failed";
    return ready(outcome);
  }

  Task<Result<PasskeyChallenge>> passkey_challenge(std::string_view email,
                                                   const RequestContext&) override {
    if (email.find('@') == std::string_view::npos && !email.empty()) {
      return failed<PasskeyChallenge>(ErrorCode::invalid_argument, "invalid email");
    }
    return ready(PasskeyChallenge{
        std::string("{\"challenge\":\"dGVzdC1jaGFsbGVuZ2U\",\"rpId\":\"example.org\"}"),
        std::string("passkey-challenge-1")});
  }

  Task<Result<AuthOutcome>> passkey_finish(std::string_view credential_json,
                                           std::string_view, const RequestContext&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    AuthOutcome outcome;
    if (credential_json.find("passkey-ok") != std::string_view::npos) {
      outcome.authenticated = true;
      outcome.actor = make_actor(std::string(LEARNER_ID), ActorKind::learner, "test-session");
      sessions_["test-session"] = outcome.actor;
      default_token_ = "test-session";
      return ready(outcome);
    }
    outcome.error = "Passkey verification failed";
    return ready(outcome);
  }

  Task<Result<std::string>> oidc_authorize_url(std::string_view provider,
                                               const RequestContext&) override {
    if (provider != "school") {
      return failed<std::string>(ErrorCode::invalid_argument, "unknown OIDC provider");
    }
    return ready(std::string("https://idp.example.org/authorize?provider=school&state=school"));
  }

  Task<Result<AuthOutcome>> oidc_callback(std::string_view code, std::string_view state,
                                          const RequestContext&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    AuthOutcome outcome;
    if (code == "oidc-ok" && state == "school") {
      outcome.authenticated = true;
      outcome.actor = make_actor(std::string(LEARNER_ID), ActorKind::learner, "test-session");
      sessions_["test-session"] = outcome.actor;
      default_token_ = "test-session";
      return ready(outcome);
    }
    outcome.error = "Single sign-on failed";
    return ready(outcome);
  }

  Task<Result<SessionActor>> step_up(std::string_view session_token, std::string_view code,
                                     const RequestContext&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(std::string(session_token));
    if (it == sessions_.end()) {
      return failed<SessionActor>(ErrorCode::permission_denied, "invalid session");
    }
    if (code != "123456") {
      return failed<SessionActor>(ErrorCode::permission_denied, "invalid step-up code");
    }
    it->second.has_step_up = true;
    SessionActor elevated = it->second;
    elevated.session_token = empty_step_up_token_ ? std::string() : std::string(session_token);
    return ready(elevated);
  }

  Task<Result<bool>> sign_out(std::string_view session_token,
                              const RequestContext&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(std::string(session_token));
    return ready(true);
  }

 private:
  std::mutex mutex_;
  std::map<std::string, SessionActor> sessions_;
  std::string default_token_{"test-session"};
  std::string csrf_override_{"csrf-test-token"};
  std::string api_token_{"cmsl_pat_test"};
  bool api_token_ok_{false};
  std::string rotation_from_;
  std::string rotation_to_;
  bool empty_step_up_token_{false};
};

class FakeBackend::Bank : public BankClient {
 public:
  Bank() {
    tasks_ = {
        TaskSummary{"two-sum", "Two Sum", "easy", 1200, {"arrays"}, false, "en"},
        TaskSummary{"a-plus-b", "A Plus B", "easy", 800, {"math"}, true, "en"},
    };
    details_.push_back(default_task_detail());
    TaskDetail second;
    second.slug = "a-plus-b";
    second.title = "A Plus B";
    second.locale = "en";
    second.statement_html = "<p>Print the sum of two integers.</p>";
    second.time_limit_ms = 1000;
    second.memory_limit_kb = 65536;
    second.starter_source = "";
    second.languages = {"cpp", "python"};
    second.examples = {ExampleCase{"1 2\n", "3\n"}};
    second.difficulty = "easy";
    second.rating = 800;
    details_.push_back(std::move(second));
  }

  void set_tasks(std::vector<TaskSummary> tasks) {
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_ = std::move(tasks);
  }

  void set_next_cursor(std::string cursor) {
    std::lock_guard<std::mutex> lock(mutex_);
    next_cursor_ = std::move(cursor);
  }

  void add_task(TaskDetail task) {
    std::lock_guard<std::mutex> lock(mutex_);
    details_.push_back(std::move(task));
  }

  Task<Result<TaskPage>> list_tasks(const SessionActor&, const TaskQuery& query) override {
    std::lock_guard<std::mutex> lock(mutex_);
    TaskPage page;
    for (const TaskSummary& task : tasks_) {
      bool matches = query.search.empty() ||
                     task.title.find(query.search) != std::string::npos ||
                     task.slug.find(query.search) != std::string::npos;
      if (!matches) {
        continue;
      }
      if (!query.track.empty() &&
          std::find(task.tags.begin(), task.tags.end(), query.track) == task.tags.end()) {
        continue;
      }
      page.items.push_back(task);
    }
    page.total = static_cast<std::int64_t>(page.items.size());
    page.next_cursor = next_cursor_;
    return ready(page);
  }

  Task<Result<TaskDetail>> get_task(const SessionActor&, std::string_view slug,
                                    std::string_view locale) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slug.empty()) {
      return failed<TaskDetail>(ErrorCode::invalid_argument, "task slug is required");
    }
    for (TaskDetail detail : details_) {
      if (detail.slug == slug) {
        if (locale == "th" && detail.locale == "en") {
          detail.locale = "th";
        }
        return ready(std::move(detail));
      }
    }
    return failed<TaskDetail>(ErrorCode::not_found, "task not found");
  }

  Task<Result<PreviewResult>> preview_statement(const SessionActor&,
                                                std::string_view markdown_source,
                                                std::string_view) override {
    if (markdown_source.empty()) {
      return failed<PreviewResult>(ErrorCode::invalid_argument, "statement source is empty");
    }
    PreviewResult result;
    result.html = "<p>" + html::escape_html(markdown_source) +
                  "</p><math display=\"block\"><mi>x</mi></math>";
    return ready(std::move(result));
  }

 private:
  std::mutex mutex_;
  std::vector<TaskSummary> tasks_;
  std::vector<TaskDetail> details_;
  std::string next_cursor_;
};

class FakeBackend::Classroom : public ClassroomClient {
 public:
  explicit Classroom(FakeBackend* owner) : owner_(owner) {}

  void set_classroom_id(std::string id) {
    std::lock_guard<std::mutex> lock(mutex_);
    classroom_id_ = std::move(id);
  }

  void set_announcement_body(std::string html) {
    std::lock_guard<std::mutex> lock(mutex_);
    announcement_body_html_ = std::move(html);
  }

  void set_language(std::string language) {
    std::lock_guard<std::mutex> lock(mutex_);
    classroom_language_ = std::move(language);
  }

  Task<Result<std::vector<ClassroomSummary>>> list_classrooms(
      const SessionActor& actor) override {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string role = actor.kind == ActorKind::learner ? "learner" : "teacher";
    return ready(std::vector<ClassroomSummary>{
        ClassroomSummary{classroom_id_, "Algorithms 101", role, classroom_language_}});
  }

  Task<Result<ClassroomStream>> get_stream(const SessionActor& actor,
                                           std::string_view classroom_id) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (classroom_id != classroom_id_) {
      return failed<ClassroomStream>(ErrorCode::not_found, "classroom not found");
    }
    ClassroomStream stream;
    stream.id = classroom_id_;
    stream.name = "Algorithms 101";
    stream.description = "Weekly lessons and practice.";
    stream.role = actor.kind == ActorKind::learner ? "learner" : "teacher";
    stream.language = classroom_language_;
    Announcement announcement;
    announcement.id = "ann-1";
    announcement.author = "Teacher";
    announcement.title = "Welcome";
    announcement.body_html = announcement_body_html_;
    announcement.created_at = "2026-01-10T08:00:00Z";
    announcement.language = classroom_language_;
    stream.announcements = {std::move(announcement)};
    return ready(std::move(stream));
  }

  Task<Result<std::vector<Assignment>>> get_assignments(
      const SessionActor&, std::string_view classroom_id) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (classroom_id != classroom_id_) {
      return failed<std::vector<Assignment>>(ErrorCode::not_found, "classroom not found");
    }
    return ready(std::vector<Assignment>{
        Assignment{"as-1", "Sorting practice", "two-sum", "2026-02-01T00:00:00Z", true, 100, 100,
                   "on_time"},
        Assignment{"as-2", "Prefix sums", "a-plus-b", "2026-02-08T00:00:00Z", false, 0, 100,
                   "penalty"},
    });
  }

  Task<Result<std::vector<Person>>> get_people(const SessionActor&,
                                               std::string_view classroom_id) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (classroom_id != classroom_id_) {
      return failed<std::vector<Person>>(ErrorCode::not_found, "classroom not found");
    }
    return ready(std::vector<Person>{
        Person{"p-1", "Test Teacher", "teacher", false},
        Person{"p-2", "Test Learner", "learner", false},
        Person{"p-3", "Guest Lecturer", "learner", true},
    });
  }

  Task<Result<std::vector<GradeRow>>> get_grades(const SessionActor&,
                                                 std::string_view classroom_id) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (classroom_id != classroom_id_) {
      return failed<std::vector<GradeRow>>(ErrorCode::not_found, "classroom not found");
    }
    return ready(std::vector<GradeRow>{
        GradeRow{"Test Learner", "Sorting practice", 100, 100, 100},
        GradeRow{"Test Learner", "Prefix sums", 80, 100, 80},
    });
  }

  Task<Result<std::vector<SimilarityPair>>> get_similarity(
      const SessionActor&, std::string_view classroom_id) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (classroom_id != classroom_id_) {
      return failed<std::vector<SimilarityPair>>(ErrorCode::not_found, "classroom not found");
    }
    return ready(std::vector<SimilarityPair>{
        SimilarityPair{"sub-1", "sub-2", 0.91, "winnowing"},
        SimilarityPair{"sub-3", "sub-4", 0.42, "tokens"},
    });
  }

  Task<Result<Announcement>> post_announcement(const SessionActor& actor,
                                               std::string_view classroom_id,
                                               std::string_view title,
                                               std::string_view body_html,
                                               std::string_view) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (classroom_id != classroom_id_) {
      return failed<Announcement>(ErrorCode::not_found, "classroom not found");
    }
    if (actor.kind == ActorKind::learner) {
      return failed<Announcement>(ErrorCode::permission_denied,
                                  "only teachers may post announcements");
    }
    if (title.empty()) {
      return failed<Announcement>(ErrorCode::invalid_argument, "title is required");
    }
    if (!html::TrustedHtml::from_sanitized(html::SanitizedSource::announcement_html, body_html)
             .has_value()) {
      return failed<Announcement>(ErrorCode::invalid_argument,
                                  "announcement body failed sanitization");
    }
    owner_->announcements_posted_.fetch_add(1);
    Announcement posted;
    posted.id = "ann-new";
    posted.author = actor.display_name;
    posted.title = std::string(title);
    posted.body_html = std::string(body_html);
    posted.created_at = "2026-01-11T08:00:00Z";
    posted.language = "en";
    return ready(std::move(posted));
  }

 private:
  FakeBackend* owner_;
  std::mutex mutex_;
  std::string classroom_id_{"class-1"};
  std::string classroom_language_{"en"};
  std::string announcement_body_html_{
      "<p>Welcome to <strong>Algorithms 101</strong>.</p>"};
};

class FakeBackend::Submission : public SubmissionClient {
 public:
  explicit Submission(FakeBackend* owner) : owner_(owner) {}

  Task<Result<SubmissionAccepted>> create_submission(const SessionActor& actor,
                                                     std::string_view task_slug,
                                                     std::string_view language,
                                                     std::string_view source,
                                                     std::string_view idempotency_key) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (actor.principal_id.empty()) {
      return failed<SubmissionAccepted>(ErrorCode::permission_denied, "sign-in required");
    }
    if (task_slug.empty() || !is_allowed_language(language)) {
      return failed<SubmissionAccepted>(ErrorCode::invalid_argument, "invalid submission");
    }
    if (source.empty()) {
      return failed<SubmissionAccepted>(ErrorCode::invalid_argument, "source is empty");
    }
    const std::string scope = actor.principal_id + "\n" +
                              request_fingerprint(task_slug, language, source);
    if (!idempotency_key.empty()) {
      const std::string scoped_key = actor.principal_id + "\n" + std::string(idempotency_key);
      const auto existing = idempotent_.find(scoped_key);
      if (existing != idempotent_.end()) {
        if (existing->second.scope != scope) {
          return failed<SubmissionAccepted>(
              ErrorCode::conflict,
              "idempotency key was already used for a different request");
        }
        return ready(existing->second.accepted);
      }
    }
    owner_->submissions_created_.fetch_add(1);
    const std::string id = "sub-" + std::to_string(next_id_++);
    const std::string run = "run-" + id.substr(4);
    SubmissionAccepted accepted{id, run, "cms.judge.events.submission." + run};
    owners_[id] = actor.principal_id;
    if (!idempotency_key.empty()) {
      idempotent_[actor.principal_id + "\n" + std::string(idempotency_key)] =
          IdempotencyRecord{scope, accepted};
    }
    return ready(std::move(accepted));
  }

  Task<Result<SubmissionStatus>> get_submission(const SessionActor& actor,
                                                std::string_view submission_id) override {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string owner = std::string(LEARNER_ID);
    const auto found = owners_.find(std::string(submission_id));
    if (found != owners_.end()) {
      owner = found->second;
    } else if (submission_id != "sub-1") {
      return failed<SubmissionStatus>(ErrorCode::not_found, "submission not found");
    }
    if (actor.principal_id != owner) {
      return failed<SubmissionStatus>(ErrorCode::permission_denied, "submission belongs elsewhere");
    }
    SubmissionStatus status;
    status.submission_id = std::string(submission_id);
    status.run_id = "run-" + std::string(submission_id).substr(4);
    status.state = "finished";
    status.verdict = "ok";
    status.score = 100;
    status.max_score = 100;
    status.stream_topic = "cms.judge.events.submission." + status.run_id;
    status.tests = {TestCaseResult{1, "ok", 12, 1024, ""},
                    TestCaseResult{2, "ok", 15, 2048, ""}};
    return ready(std::move(status));
  }

 private:
  struct IdempotencyRecord {
    std::string scope;
    SubmissionAccepted accepted;
  };

  FakeBackend* owner_;
  std::mutex mutex_;
  std::uint64_t next_id_{1};
  std::map<std::string, IdempotencyRecord> idempotent_;
  std::map<std::string, std::string> owners_;
};

class FakeBackend::Admin : public AdminClient {
 public:
  Task<Result<AdminOverview>> overview(const SessionActor& actor) override {
    if (actor.kind != ActorKind::admin || !actor.has_step_up) {
      return failed<AdminOverview>(ErrorCode::permission_denied, "admin step-up required");
    }
    AdminOverview overview;
    overview.pending_accounts = 1;
    overview.active_accounts = 42;
    overview.config_version = 7;
    overview.audit_rows = 128;
    overview.services = {{"auth", "ok"}, {"bank", "ok"}, {"submission", "ok"}};
    return ready(std::move(overview));
  }

  Task<Result<std::vector<AccountRow>>> accounts(const SessionActor& actor) override {
    if (actor.kind != ActorKind::admin || !actor.has_step_up) {
      return failed<std::vector<AccountRow>>(ErrorCode::permission_denied,
                                             "admin step-up required");
    }
    return ready(std::vector<AccountRow>{
        AccountRow{"a-1", "admin@example.org", "Test Admin", "admin", "active", "School", false},
        AccountRow{"a-2", "guest@example.org", "Guest Lecturer", "learner", "pending_approval",
                   "External", true},
    });
  }

  Task<Result<std::vector<SettingRow>>> settings(const SessionActor& actor) override {
    if (actor.kind != ActorKind::admin || !actor.has_step_up) {
      return failed<std::vector<SettingRow>>(ErrorCode::permission_denied,
                                             "admin step-up required");
    }
    return ready(std::vector<SettingRow>{
        SettingRow{"approval.default_on", "true", 3},
        SettingRow{"known_organisations", "School", 7},
    });
  }

  Task<Result<std::vector<AuditRow>>> audit(const SessionActor& actor,
                                            std::int64_t limit) override {
    if (actor.kind != ActorKind::admin || !actor.has_step_up) {
      return failed<std::vector<AuditRow>>(ErrorCode::permission_denied,
                                           "admin step-up required");
    }
    std::vector<AuditRow> rows{
        AuditRow{"ev-1", "admin", "config.apply", "config", "2026-01-10T08:00:00Z"},
        AuditRow{"ev-2", "auth", "account.approved", "a-2", "2026-01-10T08:10:00Z"},
    };
    if (limit >= 0 && static_cast<std::size_t>(limit) < rows.size()) {
      rows.resize(static_cast<std::size_t>(limit));
    }
    return ready(std::move(rows));
  }
};

FakeBackend::FakeBackend()
    : auth_(std::make_unique<Auth>()),
      bank_(std::make_unique<Bank>()),
      classroom_(std::make_unique<Classroom>(this)),
      submission_(std::make_unique<Submission>(this)),
      admin_(std::make_unique<Admin>()) {}

FakeBackend::~FakeBackend() = default;

void FakeBackend::sign_in(ActorKind kind, const std::string& session_token) {
  auth_->sign_in(kind, session_token);
}

void FakeBackend::sign_in_as(std::string principal_id, ActorKind kind,
                             const std::string& session_token) {
  auth_->sign_in_as(std::move(principal_id), kind, session_token);
}

void FakeBackend::set_session_rotation(std::string old_token, std::string rotated_token) {
  auth_->set_session_rotation(std::move(old_token), std::move(rotated_token));
}

void FakeBackend::set_empty_step_up_token(bool empty) {
  auth_->set_empty_step_up_token(empty);
}

void FakeBackend::accept_api_token(std::string token) {
  auth_->accept_api_token(std::move(token));
}

void FakeBackend::set_actor_locale(const std::string& locale) {
  auth_->set_locale(locale);
}

void FakeBackend::set_actor_csrf_token(const std::string& csrf_token) {
  auth_->set_csrf_token(csrf_token);
}

void FakeBackend::set_tasks(std::vector<TaskSummary> tasks) {
  bank_->set_tasks(std::move(tasks));
}

void FakeBackend::set_tasks_next_cursor(std::string cursor) {
  bank_->set_next_cursor(std::move(cursor));
}

void FakeBackend::add_task(TaskDetail task) { bank_->add_task(std::move(task)); }

void FakeBackend::set_classroom_id(std::string id) {
  classroom_->set_classroom_id(std::move(id));
}

void FakeBackend::set_announcement_body(std::string html) {
  classroom_->set_announcement_body(std::move(html));
}

void FakeBackend::set_classroom_language(std::string language) {
  classroom_->set_language(std::move(language));
}

GatewayServices FakeBackend::services() {
  return GatewayServices{auth_.get(), bank_.get(), classroom_.get(), submission_.get(),
                         admin_.get()};
}

std::unique_ptr<FakeBackend> make_fake_backend() { return std::make_unique<FakeBackend>(); }

}  // namespace cms::gateway
