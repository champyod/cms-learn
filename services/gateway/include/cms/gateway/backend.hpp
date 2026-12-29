#pragma once

#include <coroutine>
#include <cstdint>
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/error.hpp>

namespace cms::gateway {

/// @brief A coroutine task the gateway awaits around transport calls.
template <class T>
class Task {
 public:
  struct WaitState {
    std::mutex mutex;
    std::condition_variable cv;
    bool finished{false};
    std::function<void()> on_complete;
  };

  struct promise_type {
    std::optional<T> result;
    std::exception_ptr exception{};
    std::coroutine_handle<> continuation{};
    std::shared_ptr<WaitState> wait{std::make_shared<WaitState>()};

    Task get_return_object() noexcept {
      return Task{std::coroutine_handle<promise_type>::from_promise(*this), wait};
    }

    std::suspend_always initial_suspend() noexcept { return {}; }

    struct FinalAwaiter {
      bool await_ready() noexcept { return false; }
      std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> handle) noexcept {
        auto& promise = handle.promise();
        auto state = promise.wait;
        std::coroutine_handle<> continuation{};
        std::function<void()> callback;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          continuation = promise.continuation;
          callback = std::move(state->on_complete);
          state->finished = true;
        }
        state->cv.notify_all();
        if (callback) {
          callback();
        }
        return continuation ? continuation : std::noop_coroutine();
      }
      void await_resume() noexcept {}
    };

    FinalAwaiter final_suspend() noexcept { return {}; }

    void return_value(T value) noexcept { result.emplace(std::move(value)); }

    void unhandled_exception() noexcept { exception = std::current_exception(); }
  };

  using handle_type = std::coroutine_handle<promise_type>;

  Task() = default;
  explicit Task(handle_type handle, std::shared_ptr<WaitState> wait = nullptr) noexcept
      : handle_(handle), wait_(std::move(wait)) {}
  Task(Task&& other) noexcept
      : handle_(std::exchange(other.handle_, {})), wait_(std::move(other.wait_)) {}

  Task& operator=(Task&& other) noexcept {
    if (this != &other) {
      if (handle_) {
        handle_.destroy();
      }
      handle_ = std::exchange(other.handle_, {});
      wait_ = std::move(other.wait_);
    }
    return *this;
  }

  Task(const Task&) = delete;
  Task& operator=(const Task&) = delete;

  ~Task() {
    if (handle_) {
      handle_.destroy();
    }
  }

  struct Awaiter {
    handle_type handle;

    bool await_ready() const noexcept { return false; }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> awaiting) noexcept {
      handle.promise().continuation = awaiting;
      return handle;
    }

    T await_resume() {
      if (handle.promise().exception) {
        std::rethrow_exception(handle.promise().exception);
      }
      return std::move(*handle.promise().result);
    }
  };

  Awaiter operator co_await() & noexcept { return Awaiter{handle_}; }
  Awaiter operator co_await() && noexcept { return Awaiter{handle_}; }

  /// @brief Drives the task to completion on the calling thread.
  T sync_wait() {
    handle_.resume();
    {
      std::unique_lock<std::mutex> lock(wait_->mutex);
      wait_->cv.wait(lock, [this]() { return wait_->finished; });
    }
    if (handle_.promise().exception) {
      std::rethrow_exception(handle_.promise().exception);
    }
    return std::move(*handle_.promise().result);
  }

  /// @brief Starts the task and invokes @p callback on the thread that completes it.
  void start(std::function<void()> callback = {}) {
    {
      std::lock_guard<std::mutex> lock(wait_->mutex);
      wait_->on_complete = std::move(callback);
    }
    handle_.resume();
  }

  /// @brief Moves out the result after completion; rethrows a stored exception.
  T take_result() {
    auto& promise = handle_.promise();
    if (promise.exception) {
      std::rethrow_exception(promise.exception);
    }
    return std::move(*promise.result);
  }

 private:
  handle_type handle_{};
  std::shared_ptr<WaitState> wait_;
};

/// @brief The browser or API caller class after authentication.
enum class ActorKind : std::uint8_t {
  learner,
  teacher,
  admin,
  service,
};

/// @brief Per-request metadata forwarded to auth and downstream services.
struct RequestContext {
  std::string user_agent;
  std::string client_ip;
  std::string csrf_token;
  std::string sec_fetch_site;
  std::string origin;
  std::string request_id;
  std::string idempotency_key;
  bool is_state_changing{false};
};

/// @brief The authenticated principal and its request scope.
struct SessionActor {
  std::string principal_id;
  std::string display_name;
  ActorKind kind{ActorKind::learner};
  std::string locale{"en"};
  std::string csrf_token;
  std::string session_token;
  std::string stable_session_id;
  std::string session_id;
  std::string credential_id;
  std::string organization_id;
  std::vector<std::string> capabilities;
  bool has_step_up{false};
  bool is_external{false};
};

/// @brief WebAuthn options and challenge reference for a passkey sign-in attempt.
struct PasskeyChallenge {
  std::string options_json;
  std::string challenge_id;
};

/// @brief Outcome of a sign-in or second-factor exchange.
struct AuthOutcome {
  bool authenticated{false};
  bool requires_totp{false};
  std::string challenge_id;
  SessionActor actor;
  std::string error;
};

/// @brief One task row in the task bank list.
struct TaskSummary {
  std::string slug;
  std::string title;
  std::string difficulty;
  std::int64_t rating{0};
  std::vector<std::string> tags;
  bool is_solved{false};
  std::string language{"en"};
};

/// @brief A page of task bank entries.
struct TaskPage {
  std::vector<TaskSummary> items;
  std::string next_cursor;
  std::int64_t total{0};
};

/// @brief One example case shown on the problem page.
struct ExampleCase {
  std::string input;
  std::string output;
};

/// @brief Everything the problem solver page and API expose for one task.
struct TaskDetail {
  std::string slug;
  std::string task_id;
  int task_version{0};
  std::string title;
  std::string locale;
  std::string statement_html;
  std::int64_t time_limit_ms{2000};
  std::int64_t memory_limit_kb{262144};
  std::string starter_source;
  std::vector<std::string> languages;
  std::vector<ExampleCase> examples;
  std::string difficulty;
  std::int64_t rating{0};
};

/// @brief An announcement on a classroom stream.
struct Announcement {
  std::string id;
  std::string author;
  std::string title;
  std::string body_html;
  std::string created_at;
  std::string language{"en"};
};

/// @brief The classroom stream tab.
struct ClassroomStream {
  std::string id;
  std::string name;
  std::string description;
  std::string role;
  std::vector<Announcement> announcements;
  std::string language{"en"};
};

/// @brief One classroom entry in the classroom index.
struct ClassroomSummary {
  std::string id;
  std::string name;
  std::string role;
  std::string language{"en"};
};

/// @brief An assignment row in a classroom.
struct Assignment {
  std::string id;
  std::string title;
  std::string task_slug;
  std::string due_at;
  bool is_submitted{false};
  int score{0};
  int max_score{0};
  std::string late_policy;
};

/// @brief A person on a classroom roster.
struct Person {
  std::string id;
  std::string display_name;
  std::string role;
  bool is_external{false};
};

/// @brief A gradebook row.
struct GradeRow {
  std::string student;
  std::string assignment;
  int score{0};
  int max_score{0};
  int percent{0};
};

/// @brief A similarity comparison pair.
struct SimilarityPair {
  std::string left_submission;
  std::string right_submission;
  double score{0.0};
  std::string method;
};

/// @brief Result of an accepted submission.
struct SubmissionAccepted {
  std::string submission_id;
  std::string run_id;
  std::string stream_topic;
};

/// @brief Per-test live result pushed over SSE.
struct TestCaseResult {
  int index{0};
  std::string verdict;
  std::int64_t time_ms{0};
  std::int64_t memory_kb{0};
  std::string message;
};

/// @brief Current submission state and finished test results.
struct SubmissionStatus {
  std::string submission_id;
  std::string run_id;
  std::string state;
  std::string verdict;
  int score{0};
  int max_score{0};
  std::string stream_topic;
  std::int64_t last_seq{0};
  std::vector<TestCaseResult> tests;
};

/// @brief Sanitized Markdown/MathML preview returned by the bank service.
struct PreviewResult {
  std::string html;
  std::vector<std::string> warnings;
};

/// @brief An account row in the admin control panel.
struct AccountRow {
  std::string id;
  std::string email;
  std::string display_name;
  std::string role;
  std::string status;
  std::string organisation;
  bool is_external{false};
};

/// @brief A read-only configuration row in the admin control panel.
struct SettingRow {
  std::string key;
  std::string value;
  std::int64_t version{0};
};

/// @brief An audit trail row in the admin control panel.
struct AuditRow {
  std::string id;
  std::string actor;
  std::string action;
  std::string target;
  std::string at;
};

/// @brief The admin control panel overview payload.
struct AdminOverview {
  std::int64_t pending_accounts{0};
  std::int64_t active_accounts{0};
  std::int64_t config_version{0};
  std::int64_t audit_rows{0};
  std::vector<std::pair<std::string, std::string>> services;
};

/// @brief Query filter accepted by the task bank.
struct TaskQuery {
  std::string locale;
  std::string locale_tag;
  std::string search;
  std::string track;
  std::string cursor;
};

/// @brief Session authentication and account security operations.
class AuthClient {
 public:
  virtual ~AuthClient() = default;
  virtual Task<Result<SessionActor>> verify_session(std::string_view session_token,
                                                    const RequestContext& context = {}) = 0;
  virtual Task<Result<SessionActor>> verify_api_token(std::string_view bearer_token) = 0;
  virtual Task<Result<AuthOutcome>> password_sign_in(std::string_view email,
                                                     std::string_view password,
                                                     const RequestContext& context = {}) = 0;
  virtual Task<Result<AuthOutcome>> verify_totp(std::string_view challenge_id,
                                                std::string_view code,
                                                const RequestContext& context = {}) = 0;
  virtual Task<Result<PasskeyChallenge>> passkey_challenge(
      std::string_view email, const RequestContext& context = {}) = 0;
  virtual Task<Result<AuthOutcome>> passkey_finish(std::string_view credential_json,
                                                   std::string_view challenge_id = {},
                                                   const RequestContext& context = {}) = 0;
  virtual Task<Result<std::string>> oidc_authorize_url(std::string_view provider,
                                                       const RequestContext& context = {}) = 0;
  virtual Task<Result<AuthOutcome>> oidc_callback(std::string_view code, std::string_view state,
                                                  const RequestContext& context = {}) = 0;
  virtual Task<Result<SessionActor>> step_up(std::string_view session_token,
                                             std::string_view code,
                                             const RequestContext& context = {}) = 0;
  virtual Task<Result<bool>> sign_out(std::string_view session_token,
                                      const RequestContext& context = {}) = 0;
};

/// @brief Read operations against the task bank service.
class BankClient {
 public:
  virtual ~BankClient() = default;
  virtual Task<Result<TaskPage>> list_tasks(const SessionActor& actor, const TaskQuery& query) = 0;
  virtual Task<Result<TaskDetail>> get_task(const SessionActor& actor, std::string_view slug,
                                            std::string_view locale) = 0;
  virtual Task<Result<PreviewResult>> preview_statement(const SessionActor& actor,
                                                        std::string_view markdown_source,
                                                        std::string_view locale_tag) = 0;
};

/// @brief Classroom pages and announcement reads.
class ClassroomClient {
 public:
  virtual ~ClassroomClient() = default;
  virtual Task<Result<std::vector<ClassroomSummary>>> list_classrooms(
      const SessionActor& actor) = 0;
  virtual Task<Result<ClassroomStream>> get_stream(const SessionActor& actor,
                                                   std::string_view classroom_id) = 0;
  virtual Task<Result<std::vector<Assignment>>> get_assignments(const SessionActor& actor,
                                                                std::string_view classroom_id) = 0;
  virtual Task<Result<std::vector<Person>>> get_people(const SessionActor& actor,
                                                        std::string_view classroom_id) = 0;
  virtual Task<Result<std::vector<GradeRow>>> get_grades(const SessionActor& actor,
                                                          std::string_view classroom_id) = 0;
  virtual Task<Result<std::vector<SimilarityPair>>> get_similarity(
      const SessionActor& actor, std::string_view classroom_id) = 0;
  virtual Task<Result<Announcement>> post_announcement(const SessionActor& actor,
                                                        std::string_view classroom_id,
                                                        std::string_view title,
                                                        std::string_view body_html,
                                                        std::string_view idempotency_key = {}) = 0;
};

/// @brief Submission creation, status and stream lookups.
class SubmissionClient {
 public:
  virtual ~SubmissionClient() = default;
  virtual Task<Result<SubmissionAccepted>> create_submission(const SessionActor& actor,
                                                             std::string_view task_slug,
                                                             std::string_view language,
                                                             std::string_view source,
                                                             std::string_view idempotency_key) = 0;
  virtual Task<Result<SubmissionStatus>> get_submission(const SessionActor& actor,
                                                         std::string_view submission_id) = 0;
};

/// @brief Read operations for the admin control panel.
class AdminClient {
 public:
  virtual ~AdminClient() = default;
  virtual Task<Result<AdminOverview>> overview(const SessionActor& actor) = 0;
  virtual Task<Result<std::vector<AccountRow>>> accounts(const SessionActor& actor) = 0;
  virtual Task<Result<std::vector<SettingRow>>> settings(const SessionActor& actor) = 0;
  virtual Task<Result<std::vector<AuditRow>>> audit(const SessionActor& actor,
                                                    std::int64_t limit) = 0;
};

/// @brief Injected service endpoints the gateway calls; none opens a database connection.
struct GatewayServices {
  AuthClient* auth{nullptr};
  BankClient* bank{nullptr};
  ClassroomClient* classroom{nullptr};
  SubmissionClient* submission{nullptr};
  AdminClient* admin{nullptr};
};

/// @brief Static gateway configuration, all runtime supplied by the deployer.
struct GatewayConfig {
  std::string public_origin;
  std::string default_locale{"en"};
  std::string static_root;
  std::size_t max_source_bytes{1048576};
  std::size_t max_form_bytes{2097152};
};

/// @brief A client interface used when no live transport is configured.
GatewayServices unavailable_services();

}  // namespace cms::gateway
