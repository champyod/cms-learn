#include <cms/generate/service.hpp>

#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

#include <cms/generate/claim.hpp>
#include <cms/generate/job_request.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/status.hpp>

namespace cms::generate {
namespace {

constexpr std::string_view CALLER_FALLBACK = "gateway";
constexpr std::string_view RPC_ENQUEUE = "EnqueueGenerationJob";

auto failure(const Error& error) -> grpc::Status { return cms::rpc::to_grpc_status(error); }

auto caller_service() -> std::string {
  const auto* call = cms::rpc::current_call();
  if (call == nullptr || call->caller_service.empty()) {
    return std::string{CALLER_FALLBACK};
  }
  return call->caller_service;
}

auto parse_int64(std::string_view text, std::int64_t& out) -> bool {
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), out);
  return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

auto to_proto_state(std::string_view state) -> cms::v1::GenerationJobState {
  if (state == "queued") {
    return cms::v1::GENERATION_JOB_STATE_QUEUED;
  }
  if (state == "running") {
    return cms::v1::GENERATION_JOB_STATE_RUNNING;
  }
  if (state == "awaiting-evidence") {
    return cms::v1::GENERATION_JOB_STATE_AWAITING_EVIDENCE;
  }
  if (state == "done") {
    return cms::v1::GENERATION_JOB_STATE_DONE;
  }
  if (state == "failed") {
    return cms::v1::GENERATION_JOB_STATE_FAILED;
  }
  if (state == "cancelled") {
    return cms::v1::GENERATION_JOB_STATE_CANCELLED;
  }
  return cms::v1::GENERATION_JOB_STATE_UNSPECIFIED;
}

void set_timestamp(google::protobuf::Timestamp* stamp, std::int64_t seconds) {
  stamp->set_seconds(seconds);
  stamp->set_nanos(0);
}

auto last_value(const cms::db::PgResult& rows, int row, int column) -> std::string {
  return std::string{rows.text(row, column)};
}

auto job_id_of(const cms::db::PgResult& rows) -> std::int64_t {
  auto id = std::int64_t{0};
  (void)parse_int64(rows.text(0, 0), id);
  return id;
}

auto enqueue_in(cms::db::PgConnection& connection,
                const cms::v1::EnqueueGenerationJobRequest& request, std::string& caller,
                cms::v1::EnqueueGenerationJobResponse* response) -> Result<void> {
  const std::string& key = request.idempotency_key();
  if (!key.empty()) {
    const cms::db::PgParam lookup[3] = {cms::db::PgParam::text(caller),
                                        cms::db::PgParam::text(RPC_ENQUEUE),
                                        cms::db::PgParam::text(key)};
    const auto found = connection.exec_params(
        "SELECT response_ref FROM idempotency_keys WHERE caller_service=$1 AND rpc_name=$2 "
        "AND idempotency_key=$3 AND expires_at > now()",
        lookup);
    if (!found) {
      return std::unexpected(found.error());
    }
    if (found->row_count() > 0) {
      auto id = std::int64_t{0};
      (void)parse_int64(found->text(0, 0), id);
      response->set_job_id(id);
      response->set_state(cms::v1::GENERATION_JOB_STATE_QUEUED);
      return {};
    }
  }
  if (request.task_ref().task_id().empty() || request.task_ref().task_version() <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a generation job names a task and a positive task version"));
  }
  if (const auto valid = validate_job_request(request.brief(), request.description()); !valid) {
    return std::unexpected(valid.error());
  }
  const cms::db::PgParam insert[4] = {cms::db::PgParam::text(request.task_ref().task_id()),
                                      cms::db::PgParam::int32(request.task_ref().task_version()),
                                      cms::db::PgParam::text(request.brief()),
                                      cms::db::PgParam::text(request.description())};
  const auto row = connection.exec_params(
      "INSERT INTO generation_jobs (task_id, task_version, brief, description) "
      "VALUES ($1,$2,$3,$4) RETURNING id",
      insert);
  if (!row) {
    return std::unexpected(row.error());
  }
  const auto job_id = job_id_of(*row);
  if (!key.empty()) {
    const cms::db::PgParam saved[4] = {cms::db::PgParam::text(caller),
                                       cms::db::PgParam::text(RPC_ENQUEUE),
                                       cms::db::PgParam::text(key),
                                       cms::db::PgParam::text(std::to_string(job_id))};
    const auto written = connection.exec_params(
        "INSERT INTO idempotency_keys (caller_service, rpc_name, idempotency_key, response_ref, "
        "expires_at) VALUES ($1,$2,$3,$4, now() + interval '7 days')",
        saved);
    if (!written) {
      return std::unexpected(written.error());
    }
  }
  const auto notified = notify_generator_wake(connection, "enqueue");
  if (!notified) {
    return std::unexpected(notified.error());
  }
  response->set_job_id(job_id);
  response->set_state(cms::v1::GENERATION_JOB_STATE_QUEUED);
  return {};
}

}  // namespace

GeneratorService::GeneratorService(cms::db::PgPool& pool) : pool_(pool) {}

grpc::Status GeneratorService::EnqueueGenerationJob(grpc::ServerContext*,
                                                    const cms::v1::EnqueueGenerationJobRequest* request,
                                                    cms::v1::EnqueueGenerationJobResponse* response) {
  if (request == nullptr || response == nullptr) {
    return failure(Error::make(ErrorCode::invalid_argument, "enqueue request is missing"));
  }
  auto leased = pool_.acquire();
  if (!leased) {
    return failure(leased.error());
  }
  auto transaction = cms::db::PgTransaction::begin(*leased);
  if (!transaction) {
    return failure(transaction.error());
  }
  auto caller = caller_service();
  const auto outcome = enqueue_in(transaction->connection(), *request, caller, response);
  if (!outcome) {
    return failure(outcome.error());
  }
  if (const auto committed = transaction->commit(); !committed) {
    return failure(committed.error());
  }
  return grpc::Status::OK;
}

grpc::Status GeneratorService::GetGenerationJob(grpc::ServerContext*,
                                                const cms::v1::GetGenerationJobRequest* request,
                                                cms::v1::GetGenerationJobResponse* response) {
  if (request == nullptr || response == nullptr || request->job_id() <= 0) {
    return failure(Error::make(ErrorCode::invalid_argument, "a generation job id is required"));
  }
  auto leased = pool_.acquire();
  if (!leased) {
    return failure(leased.error());
  }
  const cms::db::PgParam job[1] = {cms::db::PgParam::int64(request->job_id())};
  const auto row = leased->exec_params(
      "SELECT id, task_id, task_version, state::text, attempts, "
      "EXTRACT(EPOCH FROM created_at)::bigint, EXTRACT(EPOCH FROM updated_at)::bigint "
      "FROM generation_jobs WHERE id=$1",
      job);
  if (!row) {
    return failure(row.error());
  }
  if (row->row_count() == 0) {
    return failure(Error::make(ErrorCode::not_found,
                               "generation job " + std::to_string(request->job_id()) + " is not in the record"));
  }
  auto job_id = std::int64_t{0};
  auto version = std::int64_t{0};
  auto attempts = std::int64_t{0};
  auto created = std::int64_t{0};
  auto updated = std::int64_t{0};
  (void)parse_int64(row->text(0, 0), job_id);
  (void)parse_int64(row->text(0, 2), version);
  (void)parse_int64(row->text(0, 4), attempts);
  (void)parse_int64(row->text(0, 5), created);
  (void)parse_int64(row->text(0, 6), updated);
  response->set_job_id(job_id);
  response->mutable_task_ref()->set_task_id(last_value(*row, 0, 1));
  response->mutable_task_ref()->set_task_version(static_cast<std::int32_t>(version));
  response->set_state(to_proto_state(row->text(0, 3)));
  response->set_attempts(static_cast<std::int32_t>(attempts));
  set_timestamp(response->mutable_created_at(), created);
  set_timestamp(response->mutable_updated_at(), updated);
  const auto artefacts = leased->exec_params(
      "SELECT step, kind, digest, EXTRACT(EPOCH FROM created_at)::bigint "
      "FROM generation_artefacts WHERE job_id=$1 ORDER BY step, id",
      job);
  if (!artefacts) {
    return failure(artefacts.error());
  }
  for (int index = 0; index < artefacts->row_count(); ++index) {
    auto* summary = response->add_artefacts();
    auto step = std::int64_t{0};
    auto at = std::int64_t{0};
    (void)parse_int64(artefacts->text(index, 0), step);
    (void)parse_int64(artefacts->text(index, 3), at);
    summary->set_step(static_cast<std::int32_t>(step));
    summary->set_kind(last_value(*artefacts, index, 1));
    summary->set_digest_sha256(last_value(*artefacts, index, 2));
    set_timestamp(summary->mutable_created_at(), at);
  }
  return grpc::Status::OK;
}

grpc::Status GeneratorService::CancelGenerationJob(grpc::ServerContext*,
                                                   const cms::v1::CancelGenerationJobRequest* request,
                                                   cms::v1::CancelGenerationJobResponse* response) {
  if (request == nullptr || response == nullptr || request->job_id() <= 0) {
    return failure(Error::make(ErrorCode::invalid_argument, "a generation job id is required"));
  }
  auto leased = pool_.acquire();
  if (!leased) {
    return failure(leased.error());
  }
  const auto cancelled = cancel_job(*leased, request->job_id());
  if (!cancelled) {
    return failure(cancelled.error());
  }
  response->set_cancelled(*cancelled);
  return grpc::Status::OK;
}

grpc::Status GeneratorService::RecordApproval(grpc::ServerContext*,
                                              const cms::v1::RecordApprovalRequest* request,
                                              cms::v1::RecordApprovalResponse* response) {
  if (request == nullptr || response == nullptr || request->job_id() <= 0) {
    return failure(Error::make(ErrorCode::invalid_argument, "a generation job id is required"));
  }
  const auto* call = cms::rpc::current_call();
  if (call == nullptr || call->claims.sub.empty()) {
    return failure(Error::make(ErrorCode::permission_denied, "an authenticated approver is required"));
  }
  auto leased = pool_.acquire();
  if (!leased) {
    return failure(leased.error());
  }
  auto transaction = cms::db::PgTransaction::begin(*leased);
  if (!transaction) {
    return failure(transaction.error());
  }
  const cms::db::PgParam job[1] = {cms::db::PgParam::int64(request->job_id())};
  const auto job_row = transaction->exec_params(
      "SELECT task_id, task_version FROM generation_jobs WHERE id=$1", job);
  if (!job_row) {
    return failure(job_row.error());
  }
  if (job_row->row_count() == 0) {
    return failure(Error::make(ErrorCode::not_found,
                               "generation job " + std::to_string(request->job_id()) + " is not in the record"));
  }
  auto version = std::int64_t{0};
  (void)parse_int64(job_row->text(0, 1), version);
  const cms::db::PgParam values[6] = {
      cms::db::PgParam::int64(request->job_id()), cms::db::PgParam::text(job_row->text(0, 0)),
      cms::db::PgParam::int32(static_cast<std::int32_t>(version)),
      cms::db::PgParam::text(call->claims.sub),
      cms::db::PgParam::text(request->approved() ? "true" : "false"),
      cms::db::PgParam::text(request->note())};
  const auto written = transaction->exec_params(
      "INSERT INTO generation_approvals "
      "(id, job_id, task_id, task_version, approver_principal_id, approved, note, decided_at) "
      "VALUES (gen_random_uuid(), $1, $2, $3, $4::uuid, $5::boolean, $6, now()) "
      "RETURNING id::text, EXTRACT(EPOCH FROM decided_at)::bigint",
      values);
  if (!written) {
    return failure(written.error());
  }
  if (const auto committed = transaction->commit(); !committed) {
    return failure(committed.error());
  }
  auto decided = std::int64_t{0};
  (void)parse_int64(written->text(0, 1), decided);
  response->set_approval_id(std::string{written->text(0, 0)});
  set_timestamp(response->mutable_decided_at(), decided);
  return grpc::Status::OK;
}

}  // namespace cms::generate
