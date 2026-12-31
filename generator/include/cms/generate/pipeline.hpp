#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/db/connection.hpp>
#include <cms/error.hpp>
#include <cms/generate/artefact.hpp>
#include <cms/generate/bank.hpp>
#include <cms/generate/brief.hpp>
#include <cms/generate/candidates.hpp>
#include <cms/generate/certify.hpp>
#include <cms/generate/claim.hpp>
#include <cms/generate/control_client.hpp>
#include <cms/generate/model.hpp>
#include <cms/generate/solution.hpp>
#include <cms/generate/specification.hpp>
#include <cms/generate/statement.hpp>
#include <cms/generate/test_plan.hpp>
#include <cms/object_store.hpp>

namespace cms::generate {

class Prover;

/// @brief What one worker run did, so its caller can say it.
struct PipelineReport {
  /// The job the worker claimed; zero when the queue held nothing claimable.
  std::int64_t job_id{0};
  /// The state the claim ended in: `done` or `failed`; empty when nothing was claimable.
  std::string state;
  /// The steps that ran, in order.
  std::vector<std::string> steps;
};

/// @brief The certifier the runner asks for its ending.
///
/// It decides the ending through the Bank service boundary: the generator's role holds no task table, so the
/// certification outcome crosses BankService::RecordCertification rather than a local write.
class Certifier {
 public:
  virtual ~Certifier() = default;

  /// @param job_id The job whose evidence is certified.
  /// @return The certificate it wrote, or the reason it wrote none.
  [[nodiscard]] virtual auto certify(std::int64_t job_id) -> Result<Certificate> = 0;
};

/// @brief The certifier the worker uses: `certify_job` in one transaction of its own.
///
/// The certificate outcome and the task's verification move together through BankService::RecordCertification, which
/// is what ADR 0046 requires of one decisive step across the service boundary.
class SqlCertifier final : public Certifier {
 public:
  /// @param client The pool of the worker's own role.
  /// @param store The store every recorded artefact is read back through.
  /// @param bank The Bank service boundary that records the certification.
  /// @param commit_id The commit the evidence was produced from, recorded so a later reader knows what was checked.
  SqlCertifier(std::shared_ptr<const cms::db::connection_config> config,
               const cms::store::ObjectStore& store, BankClient& bank,
               std::string_view commit_id);

  [[nodiscard]] auto certify(std::int64_t job_id) -> Result<Certificate> override;

 private:
  std::shared_ptr<const cms::db::connection_config> config_;
  const cms::store::ObjectStore& store_;
  BankClient& bank_;
  std::string commit_id_;
};

/// @brief Where the runner writes and what it reads back.
struct PipelinePorts {
  /// The pool the worker's connection was built from; the artefact reader takes it, so both views are named once.
  ::drogon::orm::DbClient& client;
  /// The store every cited artefact is read back through.
  const cms::store::ObjectStore& store;
  CandidateSink& candidates;
  SpecificationSink& specifications;
  ArtefactSink& artefacts;
  StatementSink& statements;
  SolutionSink& solutions;
  TestPlanSink& test_plans;
  Certifier& certifier;
  /// The Bank service boundary the brief and certification read and write through.
  BankClient& bank;
  /// The Control service boundary the judge time base is read from.
  ControlClient& control;
  /// The kernel check, or nothing when this deployment has no prover: a job without one records no proof and its
  /// certificate claims nothing about the algorithm's properties, which is a fact a reader can see.
  Prover* prover{nullptr};
  /// The model a proof is asked of, when a deployment needs a different one for that stage; absent means the model
  /// every other stage uses.
  ModelClient* proof_model{nullptr};
  /// Renews the worker's claim lease while a long step runs; absent leaves the claim to its original lease.
  std::function<Result<void>(std::int64_t, std::string_view)> renew_lease{};
};

/// @brief What the runner needs that is neither a model call nor a row: the content root it reads two files from,
/// and the judge time base one job's limits are scaled by.
struct RunnerFacts {
  /// The content tree: `topics.json` names the technique for the leak check, and `locales.json` carries every
  /// language's tag and display name (ADR 0056). Both are content, so the test and the deployment read one source, and
  /// ADR 0031 §2 keeps a language's name out of the code.
  std::filesystem::path content_root;
  /// @brief The configured judge base, `judge.time_limit_ms`. The derivation scales by base / 1000, so the default
  /// of 1000 changes nothing and a different base moves every generated limit predictably; the allowed band does not
  /// move. The pipeline reads it once per job from the settings snapshot.
  std::int64_t base_time_ms{1000};
  /// How often the claim lease is renewed while a job runs.
  std::chrono::milliseconds lease_renew_interval{120000};
};

/// @brief The brief step 1 reads, assembled from the job row and the task it belongs to.
///
/// The teacher's free text and the admin's one line are the job's own columns (ADR 0036 §2). The other rows come from
/// the task the job names: its difficulty, its topics, and the locales it ships a statement in. The technique is the
/// task's first topic, which is not a guess: the content gate requires a technique to be one of the task's topics, so
/// the first is a topic the task already declares. A task with no topic cannot name one and is refused by name.
///
/// @param database The worker's connection.
/// @param claim The job the worker holds.
/// @param bank The Bank service boundary the task's facts come from.
/// @return The brief, or a refusal naming the job, the task or the empty list it could not read.
[[nodiscard]] auto load_brief(cms::db::connection& database, const JobClaim& claim, BankClient& bank)
    -> Result<Brief>;

/// @brief Reads the locales `content/locales.json` declares: each tag with the name a prompt says.
///
/// @param content_root The content tree the worker was pointed at.
/// @return The declarations in file order, or a refusal naming the file when it is missing, unreadable, or carries an
/// entry without a tag or a name.
[[nodiscard]] auto read_locale_declarations(const std::filesystem::path& content_root)
    -> Result<std::vector<LocaleDeclaration>>;

/// @brief Runs steps 4 to 7 for a job whose step 3 is recorded, and ends the claim on the certificate.
///
/// Step 4 writes the statement for each declared locale once both leak checks pass, step 5 writes the reference and
/// every subtask's solution and proves each partial on the cases its narrowing admits, and step 6 writes the generator,
/// the checker and each subtask's cases. Each step reads the artefact of the step before it back through the digest its
/// row carries before it records anything, so no output is recorded without the step that produced it. Step 7 asks the
/// certifier, and the claim ends `done` only when the certificate says verified; anything else ends it `failed` with the
/// certificate's own checks recorded against the job (ADR 0046, ADR 0050).
///
/// @param client The model the deployer configured, or a recording of it.
/// @param database The worker's connection.
/// @param worker The name written beside the claim.
/// @param claim The job the worker holds.
/// @param ports The sinks each step already owns, the store, and the certifier.
/// @param facts The vocabulary path and the declared locales.
/// @return What ran and the state the claim ended in, or the refusal that ended it.
[[nodiscard]] auto run_second_half(ModelClient& client, cms::db::connection& database, std::string_view worker,
                                   const JobClaim& claim, PipelinePorts ports, const RunnerFacts& facts)
    -> Result<PipelineReport>;

/// @brief Claims one queued job and drives it through all seven steps (ADR 0015).
///
/// The claim is `claim_job`'s: one lease, one attempt, and the worker's name beside it. Steps 1 to 3 run here and steps
/// 4 to 7 in run_second_half, which ends the claim. Every refusal ends the attempt rather than leaving the job running:
/// the refusal is written to the artefacts sink as an inline row for the step that produced it (there is no error
/// column on the job), the claim ends `failed`, and the error carries the step's number in front of the step's own
/// words.
[[nodiscard]] auto run_pipeline(ModelClient& client, cms::db::connection& database, std::string_view worker,
                                PipelinePorts ports, const RunnerFacts& facts) -> Result<PipelineReport>;

/// @brief Drives a claim the caller already holds through all seven steps.
[[nodiscard]] auto run_claimed_job(ModelClient& client, cms::db::connection& database, std::string_view worker,
                                   const JobClaim& claim, PipelinePorts ports, const RunnerFacts& facts)
    -> Result<PipelineReport>;

/// @brief Claims one named queued job and drives it through all seven steps.
///
/// The daemon's fork/exec child passes the job id the command named, so a dispatched job is the one that runs.
[[nodiscard]] auto run_job(ModelClient& client, cms::db::connection& database, std::string_view worker,
                           std::int64_t job_id, PipelinePorts ports, const RunnerFacts& facts)
    -> Result<PipelineReport>;

/// @brief Drives a job the daemon already claimed under @p worker through all seven steps.
[[nodiscard]] auto run_resumed_job(ModelClient& client, cms::db::connection& database,
                                   std::string_view worker, std::int64_t job_id, PipelinePorts ports,
                                   const RunnerFacts& facts) -> Result<PipelineReport>;

}  // namespace cms::generate
