#include <cms/generate/artefact.hpp>
#include <cms/generate/bank.hpp>
#include <cms/generate/budget.hpp>
#include <cms/generate/candidates.hpp>
#include <cms/generate/certify.hpp>
#include <cms/generate/claim.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/control_client.hpp>
#include <cms/generate/executor.hpp>
#include <cms/generate/pipeline.hpp>
#include <cms/generate/proof.hpp>
#include <cms/generate/specification.hpp>
#include <cms/generate/transport.hpp>

#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <string_view>

#include <unistd.h>

#include <drogon/orm/DbClient.h>

#include <cms/db/connection.hpp>
#include <cms/object_store.hpp>
#include <cms/seal.hpp>

namespace {

constexpr int WORK_DONE = 0;
constexpr int WORK_FAILED = 1;
constexpr int CONFIG_REFUSED = 2;
/// The worker's model, database and store are the deployment's, so a value that never answers is reported rather than
/// waited on while a claim sits running.
constexpr double DATABASE_TIMEOUT_SECONDS = 10.0;
/// Every model call of a job shares this seed, and ADR 0015 records it beside each artefact so a completion can be
/// reproduced. The deployer's seed is not yet a record of its own; when it becomes one, this constant is what it replaces.
constexpr std::int64_t MODEL_CALL_SEED = 0;

auto fail(std::string_view message) -> int {
  std::fprintf(stderr, "cms-generate: %.*s\n", static_cast<int>(message.size()), message.data());
  return WORK_FAILED;
}

/// @return A name a person can read after a worker dies without clearing its claim: this host and this process.
auto worker_name() -> std::string {
  auto host = std::array<char, 256>{};
  if (::gethostname(host.data(), host.size()) != 0) {
    return "worker-" + std::to_string(::getpid());
  }
  return std::string{host.data()} + "-" + std::to_string(::getpid());
}

auto client_from(std::string_view database_url) -> std::shared_ptr<::drogon::orm::DbClient> {
  const auto client = ::drogon::orm::DbClient::newPgClient(std::string{database_url}, 1);
  client->setTimeout(DATABASE_TIMEOUT_SECONDS);
  return client;
}

/// Asks the database to answer before anything is claimed: an unreachable one is refused by name, and Drogon's pool is
/// never torn down from its own loop thread, which is what aborts the process when no query ever reached it.
auto database_answers(const std::shared_ptr<::drogon::orm::DbClient>& client) -> bool {
  const auto handle = cms::db::connection_handle{std::make_shared<const cms::db::connection_config>(
      cms::db::connection_config{.client = client})};
  return handle.ping_server();
}

auto run(const cms::generate::ModelConfig& config, std::optional<std::int64_t> job_id,
         std::string_view worker_override = {}) -> int {
  const auto client = client_from(config.database_url);
  if (!database_answers(client)) {
    return fail("the database named by DATABASE_URL did not answer");
  }
  auto control_client = cms::generate::make_control_client(config);
  if (!control_client) {
    return fail(control_client.error().message);
  }
  auto bank_client = cms::generate::make_bank_client(config);
  if (!bank_client) {
    return fail(bank_client.error().message);
  }
  auto control = std::shared_ptr<cms::generate::ControlClient>(std::move(*control_client));
  auto bank = std::shared_ptr<cms::generate::BankClient>(std::move(*bank_client));
  const auto store_config = cms::store::StoreConfig{.endpoint = config.store_endpoint,
                                                    .region = config.store_region,
                                                    .bucket = config.store_bucket,
                                                    .access_key_id = config.store_access_key_id,
                                                    .secret_access_key = config.store_secret_access_key};
  if (!config.store_ca_file.empty()) {
    // The AWS SDK reads its CA bundle from AWS_CA_BUNDLE; StoreConfig has no CA field.
    ::setenv("AWS_CA_BUNDLE", config.store_ca_file.c_str(), 1);
  }
  const auto store = cms::store::make_store(store_config);
  if (!store) {
    return fail(store.error().message);
  }
  if (config.execution_mode == cms::generate::ExecutionMode::delegate) {
    cms::generate::install_program_backend(cms::generate::make_judge_program_backend(config, **store));
  } else {
    cms::generate::install_program_backend(nullptr);
  }

  const auto config_ptr = std::make_shared<const cms::db::connection_config>(
      cms::db::connection_config{.client = client});
  auto connection = cms::db::connection{config_ptr};
  auto candidate_sink = cms::generate::SqlCandidateSink{*client};
  auto specification_sink = cms::generate::SqlSpecificationSink{*client, **store};
  auto artefact_sink = cms::generate::SqlArtefactSink{*client, **store};
  auto statement_sink = cms::generate::SqlStatementSink{*client, **store};
  auto solution_sink = cms::generate::SqlSolutionSink{*client, **store};
  auto test_plan_sink = cms::generate::SqlTestPlanSink{*client, **store};
  auto certifier = cms::generate::SqlCertifier{config_ptr, **store, *bank, config.commit_id};
  // A deployment with no prover records no proof and claims nothing about the algorithm's properties; one that names
  // the command runs it here, in this process's own environment, the way the compiler that builds a program does.
  const auto prover = config.prover_command.empty()
                          ? std::unique_ptr<cms::generate::Prover>{}
                          : cms::generate::make_process_prover(config.prover_command);
  // The model is the operator's record, not the environment: the client reads the effective record on its first call,
  // opens the key with the deployment's key and picks the adapter from the record's protocol. Reading at the call means a
  // disabled record fails the step by name and ends the job failed, so the operator fixes the record, not the process.
  const auto budget = std::make_shared<cms::generate::DurableLlmBudget>(config_ptr,
                                                                       config.llm_budget_per_org);
  auto budgeted_model = cms::generate::BudgetedModelClient{
      std::make_unique<cms::generate::RecordBackedClient>(
          control, std::string{cms::generate::PROMPT_VERSION}, MODEL_CALL_SEED),
      budget};
  // A deployment may ask the proof of its own model: the stage that needs an argument is not always served by the
  // model that writes the strict JSON the other stages depend on.
  auto proof_model = std::unique_ptr<cms::generate::ModelClient>{};
  if (!config.proof_model.empty()) {
    auto inner = cms::generate::RecordBackedClient::with_model(
        control, std::string{cms::generate::PROMPT_VERSION}, MODEL_CALL_SEED, config.proof_model);
    if (!inner) {
      return fail("CMS_GENERATOR_PROOF_MODEL \"" + config.proof_model + "\" cannot be used: " +
                  inner.error().message);
    }
    proof_model = std::make_unique<cms::generate::BudgetedModelClient>(std::move(*inner), budget);
  }
  const auto renew_client = client_from(config.database_url);
  const auto renew_config = std::make_shared<const cms::db::connection_config>(
      cms::db::connection_config{.client = renew_client});
  auto renew_connection = std::make_shared<cms::db::connection>(renew_config);
  const auto renew_lease = [renew_connection](std::int64_t claimed_id, std::string_view worker) -> cms::Result<void> {
    const auto renewed = cms::generate::renew_claim(*renew_connection, claimed_id, worker);
    if (!renewed) {
      return std::unexpected(renewed.error());
    }
    if (!*renewed) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::conflict,
                                              "the claim lease could not be renewed"));
    }
    return {};
  };
  const auto ports = cms::generate::PipelinePorts{.client = *client,
                                                  .store = **store,
                                                  .candidates = candidate_sink,
                                                  .specifications = specification_sink,
                                                  .artefacts = artefact_sink,
                                                  .statements = statement_sink,
                                                  .solutions = solution_sink,
                                                  .test_plans = test_plan_sink,
                                                  .certifier = certifier,
                                                  .bank = *bank,
                                                  .control = *control,
                                                  .prover = prover.get(),
                                                  .proof_model = proof_model.get(),
                                                  .renew_lease = renew_lease};
  // The vocabulary and the locale names are content (ADR 0056), read from the root the deployment names, so no
  // language is decided in this binary.
  const auto facts = cms::generate::RunnerFacts{.content_root = std::filesystem::path{config.content_root}};

  const auto worker = worker_override.empty() ? worker_name() : std::string{worker_override};
  const auto report =
      job_id.has_value()
          ? (worker_override.empty()
                 ? cms::generate::run_job(budgeted_model, connection, worker, *job_id, ports, facts)
                 : cms::generate::run_resumed_job(budgeted_model, connection, worker, *job_id, ports,
                                                  facts))
          : cms::generate::run_pipeline(budgeted_model, connection, worker, ports, facts);
  if (!report) {
    return fail(report.error().message);
  }
  if (report->job_id == 0) {
    std::println("no generation job is claimable");
    return WORK_DONE;
  }
  std::println("generation job {} ended {}", report->job_id, report->state);
  return WORK_DONE;
}

/// The generation worker: it proves its configuration is the deployer's, then claims one queued job and drives it
/// through the steps this build wires (1 to 3). A missing value names the key and never prints one.
/// @brief Certifies a hand-written task by the checks it can carry (ADR 0057) and reports the certificate.
///
/// The certifier's own pool is used, because writing a certificate and moving a verification are its grants and the
/// generator holds neither: a certificate on the generator's connection would be the privilege escalation the two roles
/// exist to prevent.
auto certify_content(const cms::generate::ModelConfig& config, std::string_view task_id) -> int {
  const auto client = client_from(config.database_url);
  if (!database_answers(client)) {
    return fail("the database named by DATABASE_URL did not answer");
  }
  const auto bank = cms::generate::make_bank_client(config);
  if (!bank) {
    return fail(bank.error().message);
  }
  const auto facts = (*bank)->latest_task(task_id);
  if (!facts) {
    return fail("task " + std::string{task_id} + " is not in the record, so there is nothing to certify: " +
                facts.error().message);
  }
  const auto certificate = cms::generate::certify_task(std::filesystem::path{config.content_root}, **bank,
                                                       task_id, facts->task_version, config.commit_id);
  if (!certificate) {
    return fail(certificate.error().message);
  }
  std::println("task {} version {} is {}", task_id, facts->task_version,
               cms::generate::outcome_name(certificate->outcome));
  for (const auto& check : certificate->checks) {
    std::println("  {}", check);
  }
  return WORK_DONE;
}

auto worker(int argc, char** argv) -> int {
  const auto check_only = argc > 1 && std::string{argv[1]} == "--check";
  const auto arguments = std::vector<std::string>(argv, argv + argc);
  const auto job_index = [&]() -> std::optional<std::size_t> {
    for (auto index = std::size_t{1}; index < arguments.size(); ++index) {
      if (arguments[index] == "--job") {
        return index;
      }
    }
    return std::nullopt;
  }();
  const auto certify_index = [&]() -> std::optional<std::size_t> {
    for (auto index = std::size_t{1}; index < arguments.size(); ++index) {
      if (arguments[index] == "--certify-content") {
        return index;
      }
    }
    return std::nullopt;
  }();
  const auto worker_index = [&]() -> std::optional<std::size_t> {
    for (auto index = std::size_t{1}; index < arguments.size(); ++index) {
      if (arguments[index] == "--worker") {
        return index;
      }
    }
    return std::nullopt;
  }();
  const auto config = cms::generate::read_model_config(cms::generate::environment_lookup());
  if (!config) {
    std::fprintf(stderr, "cms-generate: %s\n", config.error().message.c_str());
    return CONFIG_REFUSED;
  }
  // Configured here, once, before any work: every model record's key is stored sealed, so without the deployment's key
  // the first job would fail at its first step while the record it read looked correct.
  const auto sealed = cms::seal::configure(config->seal_key);
  if (!sealed) {
    std::fprintf(stderr, "cms-generate: %s\n", sealed.error().message.c_str());
    return CONFIG_REFUSED;
  }
  if (check_only) {
    return WORK_DONE;
  }
  if (certify_index.has_value()) {
    if (*certify_index + 1 >= arguments.size()) {
      return fail("--certify-content needs a task id: cms-generate --certify-content <task>");
    }
    return certify_content(*config, arguments[*certify_index + 1]);
  }
  auto job_id = std::optional<std::int64_t>{};
  auto worker_override = std::string{};
  if (worker_index.has_value()) {
    if (*worker_index + 1 >= arguments.size() || arguments[*worker_index + 1].empty()) {
      return fail("--worker needs a non-empty worker name");
    }
    worker_override = arguments[*worker_index + 1];
  }
  if (job_index.has_value()) {
    if (*job_index + 1 >= arguments.size()) {
      return fail("--job needs a job id: cms-generate --job <id>");
    }
    auto id = std::int64_t{0};
    const auto& text = arguments[*job_index + 1];
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), id);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || id <= 0) {
      return fail("--job takes a positive whole number, not \"" + text + "\"");
    }
    job_id = id;
  }
  return run(*config, job_id, worker_override);
}

}  // namespace

// An exception leaving main ends the process through std::terminate with no message an operator can act on;
// catching it here reports the same line the error paths do.
auto main(int argc, char** argv) -> int {
  try {
    return worker(argc, argv);
  } catch (const std::exception& error) {
    return fail(error.what());
  }
}
