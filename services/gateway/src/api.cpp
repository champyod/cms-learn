#include <cms/gateway/api.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/json.hpp>
#include <cms/gateway/url.hpp>

namespace cms::gateway::api {
namespace {

void write_test(JsonWriter& writer, const TestCaseResult& test) {
  writer.begin_object();
  writer.key("index").number(test.index);
  writer.key("verdict").string(test.verdict);
  writer.key("time_ms").number(test.time_ms);
  writer.key("memory_kb").number(test.memory_kb);
  writer.key("message").string(test.message);
  writer.end_object();
}

}  // namespace

std::string task_page_json(const TaskPage& page) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("items").begin_array();
  for (const TaskSummary& task : page.items) {
    writer.begin_object();
    writer.key("slug").string(task.slug);
    writer.key("title").string(task.title);
    writer.key("difficulty").string(task.difficulty);
    writer.key("rating").number(task.rating);
    writer.key("is_solved").boolean(task.is_solved);
    writer.key("tags").begin_array();
    for (const std::string& tag : task.tags) {
      writer.string(tag);
    }
    writer.end_array();
    writer.end_object();
  }
  writer.end_array();
  writer.key("next_cursor").string(page.next_cursor);
  writer.key("total").number(page.total);
  writer.end_object();
  return writer.str();
}

std::string task_detail_json(const TaskDetail& task, std::string_view sanitized_html) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("slug").string(task.slug);
  writer.key("title").string(task.title);
  writer.key("locale").string(task.locale);
  writer.key("statement_html").string(sanitized_html);
  writer.key("time_limit_ms").number(task.time_limit_ms);
  writer.key("memory_limit_kb").number(task.memory_limit_kb);
  writer.key("starter_source").string(task.starter_source);
  writer.key("difficulty").string(task.difficulty);
  writer.key("rating").number(task.rating);
  writer.key("languages").begin_array();
  for (const std::string& language : task.languages) {
    writer.string(language);
  }
  writer.end_array();
  writer.key("examples").begin_array();
  for (const ExampleCase& example : task.examples) {
    writer.begin_object();
    writer.key("input").string(example.input);
    writer.key("output").string(example.output);
    writer.end_object();
  }
  writer.end_array();
  writer.end_object();
  return writer.str();
}

std::string submission_accepted_json(const SubmissionAccepted& accepted) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("submission_id").string(accepted.submission_id);
  writer.key("run_id").string(accepted.run_id);
  writer.key("stream_url")
      .string("/api/v1/submissions/" + url_encode(accepted.submission_id) + "/stream");
  writer.end_object();
  return writer.str();
}

std::string submission_status_json(const SubmissionStatus& status) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("submission_id").string(status.submission_id);
  writer.key("run_id").string(status.run_id);
  writer.key("state").string(status.state);
  writer.key("verdict").string(status.verdict);
  writer.key("score").number(status.score);
  writer.key("max_score").number(status.max_score);
  writer.key("stream_url")
      .string("/api/v1/submissions/" + url_encode(status.submission_id) + "/stream");
  writer.key("tests").begin_array();
  for (const TestCaseResult& test : status.tests) {
    write_test(writer, test);
  }
  writer.end_array();
  writer.end_object();
  return writer.str();
}

std::string assignments_json(const std::vector<Assignment>& assignments) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("items").begin_array();
  for (const Assignment& assignment : assignments) {
    writer.begin_object();
    writer.key("id").string(assignment.id);
    writer.key("title").string(assignment.title);
    writer.key("task_slug").string(assignment.task_slug);
    writer.key("due_at").string(assignment.due_at);
    writer.key("is_submitted").boolean(assignment.is_submitted);
    writer.key("score").number(assignment.score);
    writer.key("max_score").number(assignment.max_score);
    writer.key("late_policy").string(assignment.late_policy);
    writer.end_object();
  }
  writer.end_array();
  writer.end_object();
  return writer.str();
}

std::string people_json(const std::vector<Person>& people) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("items").begin_array();
  for (const Person& person : people) {
    writer.begin_object();
    writer.key("id").string(person.id);
    writer.key("display_name").string(person.display_name);
    writer.key("role").string(person.role);
    writer.key("is_external").boolean(person.is_external);
    writer.end_object();
  }
  writer.end_array();
  writer.end_object();
  return writer.str();
}

std::string grades_json(const std::vector<GradeRow>& grades) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("items").begin_array();
  for (const GradeRow& grade : grades) {
    writer.begin_object();
    writer.key("student").string(grade.student);
    writer.key("assignment").string(grade.assignment);
    writer.key("score").number(grade.score);
    writer.key("max_score").number(grade.max_score);
    writer.key("percent").number(grade.percent);
    writer.end_object();
  }
  writer.end_array();
  writer.end_object();
  return writer.str();
}

std::string similarity_json(const std::vector<SimilarityPair>& pairs) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("items").begin_array();
  for (const SimilarityPair& pair : pairs) {
    writer.begin_object();
    writer.key("left_submission").string(pair.left_submission);
    writer.key("right_submission").string(pair.right_submission);
    writer.key("score").raw(std::to_string(pair.score));
    writer.key("method").string(pair.method);
    writer.end_object();
  }
  writer.end_array();
  writer.end_object();
  return writer.str();
}

std::string admin_overview_json(const AdminOverview& overview) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("pending_accounts").number(overview.pending_accounts);
  writer.key("active_accounts").number(overview.active_accounts);
  writer.key("config_version").number(overview.config_version);
  writer.key("audit_rows").number(overview.audit_rows);
  writer.key("services").begin_array();
  for (const auto& [name, state] : overview.services) {
    writer.begin_object();
    writer.key("name").string(name);
    writer.key("state").string(state);
    writer.end_object();
  }
  writer.end_array();
  writer.end_object();
  return writer.str();
}

std::string error_json(std::string_view code, std::string_view message) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("error").begin_object();
  writer.key("code").string(code);
  writer.key("message").string(message);
  writer.end_object();
  writer.end_object();
  return writer.str();
}

std::string judge_test_event_json(const TestCaseResult& result, std::string_view run_state) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("run_state").string(run_state);
  writer.key("test");
  write_test(writer, result);
  writer.end_object();
  return writer.str();
}

}  // namespace cms::gateway::api
