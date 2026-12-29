#include <cms/gateway/backend.hpp>

#include <string>
#include <utility>

namespace cms::gateway {
namespace {

template <class T>
Task<Result<T>> unavailable() {
  co_return std::unexpected(
      Error::make(ErrorCode::unavailable, "live transport is not configured"));
}

class UnavailableAuth : public AuthClient {
 public:
  Task<Result<SessionActor>> verify_session(std::string_view, const RequestContext&) override {
    return unavailable<SessionActor>();
  }
  Task<Result<SessionActor>> verify_api_token(std::string_view) override {
    return unavailable<SessionActor>();
  }
  Task<Result<AuthOutcome>> password_sign_in(std::string_view, std::string_view,
                                              const RequestContext&) override {
    return unavailable<AuthOutcome>();
  }
  Task<Result<AuthOutcome>> verify_totp(std::string_view, std::string_view,
                                         const RequestContext&) override {
    return unavailable<AuthOutcome>();
  }
  Task<Result<PasskeyChallenge>> passkey_challenge(std::string_view,
                                                   const RequestContext&) override {
    return unavailable<PasskeyChallenge>();
  }
  Task<Result<AuthOutcome>> passkey_finish(std::string_view, std::string_view,
                                           const RequestContext&) override {
    return unavailable<AuthOutcome>();
  }
  Task<Result<std::string>> oidc_authorize_url(std::string_view,
                                               const RequestContext&) override {
    return unavailable<std::string>();
  }
  Task<Result<AuthOutcome>> oidc_callback(std::string_view, std::string_view,
                                          const RequestContext&) override {
    return unavailable<AuthOutcome>();
  }
  Task<Result<SessionActor>> step_up(std::string_view, std::string_view,
                                     const RequestContext&) override {
    return unavailable<SessionActor>();
  }
  Task<Result<bool>> sign_out(std::string_view, const RequestContext&) override {
    return unavailable<bool>();
  }
};

class UnavailableBank : public BankClient {
 public:
  Task<Result<TaskPage>> list_tasks(const SessionActor&, const TaskQuery&) override {
    return unavailable<TaskPage>();
  }
  Task<Result<TaskDetail>> get_task(const SessionActor&, std::string_view,
                                    std::string_view) override {
    return unavailable<TaskDetail>();
  }
  Task<Result<PreviewResult>> preview_statement(const SessionActor&, std::string_view,
                                                std::string_view) override {
    return unavailable<PreviewResult>();
  }
};

class UnavailableClassroom : public ClassroomClient {
 public:
  Task<Result<std::vector<ClassroomSummary>>> list_classrooms(const SessionActor&) override {
    return unavailable<std::vector<ClassroomSummary>>();
  }
  Task<Result<ClassroomStream>> get_stream(const SessionActor&, std::string_view) override {
    return unavailable<ClassroomStream>();
  }
  Task<Result<std::vector<Assignment>>> get_assignments(const SessionActor&,
                                                        std::string_view) override {
    return unavailable<std::vector<Assignment>>();
  }
  Task<Result<std::vector<Person>>> get_people(const SessionActor&, std::string_view) override {
    return unavailable<std::vector<Person>>();
  }
  Task<Result<std::vector<GradeRow>>> get_grades(const SessionActor&,
                                                 std::string_view) override {
    return unavailable<std::vector<GradeRow>>();
  }
  Task<Result<std::vector<SimilarityPair>>> get_similarity(const SessionActor&,
                                                           std::string_view) override {
    return unavailable<std::vector<SimilarityPair>>();
  }
  Task<Result<Announcement>> post_announcement(const SessionActor&, std::string_view,
                                               std::string_view, std::string_view,
                                               std::string_view) override {
    return unavailable<Announcement>();
  }
};

class UnavailableSubmission : public SubmissionClient {
 public:
  Task<Result<SubmissionAccepted>> create_submission(const SessionActor&, std::string_view,
                                                     std::string_view, std::string_view,
                                                     std::string_view) override {
    return unavailable<SubmissionAccepted>();
  }
  Task<Result<SubmissionStatus>> get_submission(const SessionActor&, std::string_view) override {
    return unavailable<SubmissionStatus>();
  }
};

class UnavailableAdmin : public AdminClient {
 public:
  Task<Result<AdminOverview>> overview(const SessionActor&) override {
    return unavailable<AdminOverview>();
  }
  Task<Result<std::vector<AccountRow>>> accounts(const SessionActor&) override {
    return unavailable<std::vector<AccountRow>>();
  }
  Task<Result<std::vector<SettingRow>>> settings(const SessionActor&) override {
    return unavailable<std::vector<SettingRow>>();
  }
  Task<Result<std::vector<AuditRow>>> audit(const SessionActor&, std::int64_t) override {
    return unavailable<std::vector<AuditRow>>();
  }
};

}  // namespace

GatewayServices unavailable_services() {
  static UnavailableAuth auth;
  static UnavailableBank bank;
  static UnavailableClassroom classroom;
  static UnavailableSubmission submission;
  static UnavailableAdmin admin;
  return GatewayServices{&auth, &bank, &classroom, &submission, &admin};
}

}  // namespace cms::gateway
