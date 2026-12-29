#include "live_common.hpp"

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

#include <cms/gateway/html.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/classroom.grpc.pb.h>

namespace cms::gateway::live_detail {
namespace {

constexpr std::int32_t LIST_PAGE_SIZE = 100;
constexpr std::int32_t SIMILARITY_PAIR_PAGE_SIZE = 200;

int round_score(double value) {
  if (!std::isfinite(value)) {
    return 0;
  }
  return static_cast<int>(std::llround(value));
}

class LiveClassroomClient final : public ClassroomClient {
 public:
  explicit LiveClassroomClient(SharedChannels channels)
      : channels_(std::move(channels)),
        stub_(cms::v1::ClassroomService::NewStub(channels_.classroom)) {}

  Task<Result<std::vector<ClassroomSummary>>> list_classrooms(
      const SessionActor& actor) override {
    cms::v1::ListClassroomsRequest request;
    request.mutable_page()->set_page_size(LIST_PAGE_SIZE);
    cms::v1::ListClassroomsResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncListClassrooms(&context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    std::vector<ClassroomSummary> rows;
    for (const auto& classroom : response.classrooms()) {
      ClassroomSummary summary;
      summary.id = classroom.classroom_id();
      summary.name = classroom.title();
      summary.role = classroom_role_token(classroom.role(), actor.kind);
      summary.language =
          classroom.content_locale().empty() ? "en" : classroom.content_locale();
      rows.push_back(std::move(summary));
    }
    co_return rows;
  }

  Task<Result<ClassroomStream>> get_stream(const SessionActor& actor,
                                           std::string_view classroom_id) override {
    cms::v1::GetClassroomRequest request;
    request.set_classroom_id(std::string(classroom_id));
    cms::v1::GetClassroomResponse classroom;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, classroom,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncGetClassroom(&context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    cms::v1::ListAnnouncementsRequest announcements_request;
    announcements_request.set_classroom_id(std::string(classroom_id));
    announcements_request.mutable_page()->set_page_size(LIST_PAGE_SIZE);
    cms::v1::ListAnnouncementsResponse announcements;
    CallContext announcements_context_holder;
    auto& announcements_context = announcements_context_holder.context();
    if (auto stamped = stamp_call(announcements_context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto announcements_status = co_await async_unary(
        *channels_.async, announcements,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncListAnnouncements(&announcements_context,
                                                      announcements_request, cq);
        });
    if (!announcements_status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(announcements_status));
    }
    ClassroomStream stream;
    stream.id = classroom.classroom_id().empty() ? std::string(classroom_id)
                                                  : classroom.classroom_id();
    stream.name = classroom.title();
    stream.description = classroom.description();
    stream.role = classroom_role_token(classroom.role(), actor.kind);
    stream.language = classroom.content_locale().empty() ? "en" : classroom.content_locale();
    for (const auto& row : announcements.announcements()) {
      Announcement announcement;
      announcement.id = row.announcement_id();
      announcement.author =
          row.author_display_name().empty() ? "Staff" : row.author_display_name();
      announcement.title = row.title();
      announcement.body_html = row.body_html();
      announcement.created_at = rfc3339_from_timestamp(row.posted_at());
      announcement.language = stream.language;
      stream.announcements.push_back(std::move(announcement));
    }
    co_return stream;
  }

  Task<Result<std::vector<Assignment>>> get_assignments(
      const SessionActor& actor, std::string_view classroom_id) override {
    cms::v1::ListAssignmentsRequest request;
    request.set_classroom_id(std::string(classroom_id));
    request.set_principal_id(actor.principal_id);
    request.mutable_page()->set_page_size(LIST_PAGE_SIZE);
    cms::v1::ListAssignmentsResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncListAssignments(&context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    std::vector<Assignment> rows;
    for (const auto& item : response.assignments()) {
      Assignment assignment;
      assignment.id = item.assignment_id();
      assignment.title = item.title();
      assignment.task_slug =
          item.task_slug().empty() ? item.task_ref().task_id() : item.task_slug();
      assignment.due_at = rfc3339_from_timestamp(item.due_at());
      assignment.is_submitted = item.is_submitted();
      assignment.score = round_score(item.score());
      assignment.max_score = round_score(item.max_score());
      assignment.late_policy = late_policy_token(item.late_policy());
      rows.push_back(std::move(assignment));
    }
    co_return rows;
  }

  Task<Result<std::vector<Person>>> get_people(const SessionActor& actor,
                                               std::string_view classroom_id) override {
    cms::v1::ListMembersRequest request;
    request.set_classroom_id(std::string(classroom_id));
    request.mutable_page()->set_page_size(LIST_PAGE_SIZE);
    cms::v1::ListMembersResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncListMembers(&context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    std::vector<Person> rows;
    for (const auto& member : response.members()) {
      Person person;
      person.id = member.principal_id();
      person.display_name =
          member.display_name().empty() ? member.principal_id() : member.display_name();
      person.role = classroom_role_token(member.role(), ActorKind::learner);
      person.is_external = member.is_external();
      rows.push_back(std::move(person));
    }
    co_return rows;
  }

  Task<Result<std::vector<GradeRow>>> get_grades(const SessionActor& actor,
                                                 std::string_view classroom_id) override {
    cms::v1::GetGradebookRequest request;
    request.set_classroom_id(std::string(classroom_id));
    request.mutable_page()->set_page_size(LIST_PAGE_SIZE);
    cms::v1::GetGradebookResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncGetGradebook(&context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    std::vector<GradeRow> rows;
    for (const auto& gradebook_row : response.rows()) {
      const std::string student = gradebook_row.display_name().empty()
                                      ? gradebook_row.principal_id()
                                      : gradebook_row.display_name();
      for (const auto& cell : gradebook_row.cells()) {
        GradeRow row;
        row.student = student;
        row.assignment = cell.assignment_id();
        for (const auto& assignment : response.assignments()) {
          if (assignment.assignment_id() == cell.assignment_id()) {
            row.assignment = assignment.title();
            break;
          }
        }
        row.max_score = round_score(cell.max_score());
        row.score = round_score(cell.final_score());
        row.percent = row.max_score > 0 ? round_score(100.0 * static_cast<double>(row.score) /
                                                      static_cast<double>(row.max_score))
                                        : 0;
        rows.push_back(std::move(row));
      }
    }
    co_return rows;
  }

  Task<Result<std::vector<SimilarityPair>>> get_similarity(
      const SessionActor& actor, std::string_view classroom_id) override {
    cms::v1::ListSimilarityRunsRequest runs_request;
    runs_request.set_classroom_id(std::string(classroom_id));
    runs_request.mutable_page()->set_page_size(1);
    cms::v1::ListSimilarityRunsResponse runs;
    CallContext runs_context_holder;
    auto& runs_context = runs_context_holder.context();
    if (auto stamped = stamp_call(runs_context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto runs_status = co_await async_unary(
        *channels_.async, runs,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncListSimilarityRuns(&runs_context, runs_request, cq);
        });
    if (!runs_status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(runs_status));
    }
    if (runs.runs().empty() || runs.runs(0).run_id().empty()) {
      co_return std::vector<SimilarityPair>{};
    }
    cms::v1::GetSimilarityRunRequest run_request;
    run_request.set_run_id(runs.runs(0).run_id());
    run_request.mutable_page()->set_page_size(SIMILARITY_PAIR_PAGE_SIZE);
    cms::v1::GetSimilarityRunResponse run;
    CallContext run_context_holder;
    auto& run_context = run_context_holder.context();
    if (auto stamped = stamp_call(run_context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto run_status = co_await async_unary(
        *channels_.async, run,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncGetSimilarityRun(&run_context, run_request, cq);
        });
    if (!run_status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(run_status));
    }
    std::vector<SimilarityPair> pairs;
    for (const auto& item : run.pairs()) {
      SimilarityPair pair;
      pair.left_submission = item.left_submission_id();
      pair.right_submission = item.right_submission_id();
      pair.score = item.similarity_score();
      pair.method = item.method().empty() ? "winnowing" : item.method();
      pairs.push_back(std::move(pair));
    }
    co_return pairs;
  }

  Task<Result<Announcement>> post_announcement(const SessionActor& actor,
                                               std::string_view classroom_id,
                                               std::string_view title,
                                               std::string_view body_html,
                                               std::string_view idempotency_key) override {
    if (title.empty()) {
      co_return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "title is required"));
    }
    if (!html::TrustedHtml::from_sanitized(html::SanitizedSource::announcement_html, body_html)
             .has_value()) {
      co_return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "announcement body failed sanitization"));
    }
    cms::v1::PostAnnouncementRequest request;
    request.set_idempotency_key(scoped_idempotency_key(actor, idempotency_key));
    request.set_classroom_id(std::string(classroom_id));
    request.set_title(std::string(title));
    request.set_body_html(std::string(body_html));
    cms::v1::PostAnnouncementResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "classroom",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncPostAnnouncement(&context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    Announcement posted;
    posted.id = response.announcement_id();
    posted.author = actor.display_name.empty() ? "Staff" : actor.display_name;
    posted.title = std::string(title);
    posted.body_html = std::string(body_html);
    posted.created_at = rfc3339_from_timestamp(response.posted_at());
    posted.language = "en";
    co_return posted;
  }

 private:
  SharedChannels channels_;
  std::unique_ptr<cms::v1::ClassroomService::Stub> stub_;
};

}  // namespace

std::unique_ptr<ClassroomClient> make_live_classroom_client(const SharedChannels& channels) {
  return std::make_unique<LiveClassroomClient>(channels);
}

}  // namespace cms::gateway::live_detail
