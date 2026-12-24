#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <cms/gateway/backend.hpp>

namespace cms::gateway {

/// @brief In-memory backend implementing every gateway interface for tests and offline runs.
class FakeBackend {
 public:
  FakeBackend();
  ~FakeBackend();
  FakeBackend(const FakeBackend&) = delete;
  FakeBackend& operator=(const FakeBackend&) = delete;

  /// @brief Makes the fake recognize one browser session token.
  void sign_in(ActorKind kind = ActorKind::learner,
               const std::string& session_token = "test-session");

  /// @brief Makes the fake recognize an additional session token for a distinct principal.
  void sign_in_as(std::string principal_id, ActorKind kind, const std::string& session_token);

  /// @brief Makes the next verification of old_token return rotated_token.
  void set_session_rotation(std::string old_token, std::string rotated_token);

  /// @brief Makes the fake API token resolve to the signed-in actor.
  void accept_api_token(std::string token = "cmsl_pat_test");

  /// @brief Sets the task list returned by list_tasks.
  void set_tasks(std::vector<TaskSummary> tasks);

  /// @brief Sets the next cursor returned by list_tasks.
  void set_tasks_next_cursor(std::string cursor);

  /// @brief Makes step_up return an actor with an empty session token.
  void set_empty_step_up_token(bool empty);

  /// @brief Adds a task returned by get_task.
  void add_task(TaskDetail task);

  /// @brief Sets the classroom id served by the classroom client.
  void set_classroom_id(std::string id);

  /// @brief Sets the HTML body served for the default classroom announcement.
  void set_announcement_body(std::string html);

  /// @brief Sets the declared content language served by the classroom client.
  void set_classroom_language(std::string language);

  /// @brief Number of submissions accepted so far.
  [[nodiscard]] std::size_t submissions_created() const {
    return submissions_created_.load();
  }

  /// @brief Number of announcement posts accepted so far.
  [[nodiscard]] std::size_t announcements_posted() const {
    return announcements_posted_.load();
  }

  /// @brief Sets the locale reported by every active fake session.
  void set_actor_locale(const std::string& locale);

  /// @brief Sets the csrf token reported by every active fake session.
  void set_actor_csrf_token(const std::string& csrf_token);

  /// @brief The services view pointing at this fake.
  [[nodiscard]] GatewayServices services();

 private:
  class Auth;
  class Bank;
  class Classroom;
  class Submission;
  class Admin;

  std::unique_ptr<Auth> auth_;
  std::unique_ptr<Bank> bank_;
  std::unique_ptr<Classroom> classroom_;
  std::unique_ptr<Submission> submission_;
  std::unique_ptr<Admin> admin_;
  std::atomic<std::size_t> submissions_created_{0};
  std::atomic<std::size_t> announcements_posted_{0};
};

/// @brief Returns a fake backend instance bound to the given services struct.
std::unique_ptr<FakeBackend> make_fake_backend();

}  // namespace cms::gateway
