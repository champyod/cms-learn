#include "live_common.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include <cms/gateway/messages.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/bank.grpc.pb.h>

namespace cms::gateway::live_detail {
namespace {

std::string localized_title(const google::protobuf::Map<std::string, std::string>& titles,
                            std::string_view locale_tag, std::string_view title_en,
                            std::string_view title_th) {
  const std::string tag{locale_tag};
  if (auto found = titles.find(tag); found != titles.end() && !found->second.empty()) {
    return found->second;
  }
  if (const std::size_t dash = tag.find('-'); dash != std::string::npos) {
    if (auto found = titles.find(tag.substr(0, dash));
        found != titles.end() && !found->second.empty()) {
      return found->second;
    }
  }
  if (ui::catalog_locale(locale_tag) == "th") {
    return title_th.empty() ? std::string(title_en) : std::string(title_th);
  }
  return title_en.empty() ? std::string(title_th) : std::string(title_en);
}

TaskSummary map_summary(const cms::v1::TaskSummary& task, std::string_view locale_tag) {
  TaskSummary summary;
  summary.slug = task.slug().empty() ? task.ref().task_id() : task.slug();
  summary.title = localized_title(task.titles(), locale_tag, task.title_en(), task.title_th());
  summary.difficulty = task.difficulty_label();
  summary.rating = static_cast<std::int64_t>(task.rating());
  summary.tags.assign(task.topic_ids().begin(), task.topic_ids().end());
  summary.is_solved = task.is_solved();
  summary.language = std::string(ui::catalog_locale(locale_tag));
  return summary;
}

TaskDetail map_detail(const cms::v1::TaskDetail& task, std::string_view slug,
                      std::string_view locale_tag) {
  TaskDetail detail;
  detail.slug = task.slug().empty() ? std::string(slug) : task.slug();
  detail.task_id = task.summary().ref().task_id();
  detail.task_version = task.summary().ref().task_version();
  detail.title = localized_title(task.summary().titles(), locale_tag,
                                 task.summary().title_en(), task.summary().title_th());
  detail.locale = std::string(ui::catalog_locale(locale_tag));
  detail.statement_html = task.statement_html();
  detail.time_limit_ms = task.time_limit_ms();
  detail.memory_limit_kb = task.memory_limit_kb() > 0
                               ? task.memory_limit_kb()
                               : static_cast<std::int64_t>(task.memory_used_limit_mb()) * 1024;
  detail.starter_source = task.starter_source();
  detail.languages.assign(task.language_tokens().begin(), task.language_tokens().end());
  for (const auto& example : task.examples()) {
    detail.examples.push_back(ExampleCase{example.input(), example.output()});
  }
  detail.difficulty = task.difficulty_label();
  detail.rating = static_cast<std::int64_t>(task.rating());
  return detail;
}

class LiveBankClient final : public BankClient {
 public:
  LiveBankClient(SharedChannels channels, TaskMetadataCache* cache)
      : channels_(std::move(channels)),
        stub_(cms::v1::BankService::NewStub(channels_.bank)),
        cache_(cache) {}

  Task<Result<TaskPage>> list_tasks(const SessionActor& actor,
                                    const TaskQuery& query) override {
    const std::string tag = query.locale_tag.empty() ? query.locale : query.locale_tag;
    cms::v1::ListTasksRequest request;
    request.set_locale(proto_locale(tag));
    request.set_locale_tag(tag);
    request.set_status(cms::v1::TASK_STATUS_PUBLISHED);
    if (!query.search.empty()) {
      request.set_search(query.search);
    }
    if (!query.track.empty()) {
      request.set_track_id(query.track);
    }
    if (!actor.principal_id.empty()) {
      request.set_principal_id(actor.principal_id);
    }
    request.mutable_page()->set_page_size(50);
    if (!query.cursor.empty()) {
      request.mutable_page()->set_page_token(query.cursor);
    }
    cms::v1::ListTasksResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "bank",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) { return stub_->PrepareAsyncListTasks(&context, request, cq); });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    TaskPage page;
    page.total = response.total();
    page.next_cursor = response.page_info().next_page_token();
    for (const auto& task : response.tasks()) {
      page.items.push_back(map_summary(task, tag));
    }
    co_return page;
  }

  Task<Result<TaskDetail>> get_task(const SessionActor& actor, std::string_view slug,
                                    std::string_view locale_tag) override {
    if (slug.empty()) {
      co_return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "task slug is required"));
    }
    cms::v1::GetTaskRequest request;
    request.set_task_slug(std::string(slug));
    request.set_locale(proto_locale(locale_tag));
    request.set_locale_tag(std::string(locale_tag));
    cms::v1::GetTaskResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "bank",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) { return stub_->PrepareAsyncGetTask(&context, request, cq); });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (response.task().slug().empty() && response.task().summary().ref().task_id().empty()) {
      co_return std::unexpected(Error::make(ErrorCode::not_found, "task not found"));
    }
    TaskDetail detail = map_detail(response.task(), slug, locale_tag);
    if (cache_ != nullptr && !detail.task_id.empty() && detail.task_version > 0) {
      cache_->remember(slug, TaskMetadata{detail.task_id, detail.task_version});
    }
    co_return detail;
  }

  Task<Result<PreviewResult>> preview_statement(const SessionActor& actor,
                                                std::string_view markdown_source,
                                                std::string_view locale_tag) override {
    cms::v1::PreviewStatementRequest request;
    request.set_markdown_source(std::string(markdown_source));
    request.set_locale_tag(std::string(locale_tag));
    cms::v1::PreviewStatementResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "bank",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncPreviewStatement(&context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    PreviewResult result;
    result.html = response.sanitized_html();
    result.warnings.assign(response.warnings().begin(), response.warnings().end());
    co_return result;
  }

 private:
  SharedChannels channels_;
  std::unique_ptr<cms::v1::BankService::Stub> stub_;
  TaskMetadataCache* cache_;
};

}  // namespace

std::unique_ptr<BankClient> make_live_bank_client(const SharedChannels& channels,
                                                  TaskMetadataCache* cache) {
  return std::make_unique<LiveBankClient>(channels, cache);
}

}  // namespace cms::gateway::live_detail
