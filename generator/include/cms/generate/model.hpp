#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/db/connection.hpp>
#include <cms/error.hpp>

namespace cms::generate {

/// @brief One completion, and the facts that make it reproducible: which model, which prompt version, which seed
/// and which call in the job. ADR 0028 keeps every one of those the deployer's configuration, and ADR 0015 needs
/// them recorded beside the artefact the call produced.
struct ModelCall {
  std::string model_id;
  std::string prompt_version;
  std::int64_t seed{0};
  std::int32_t call_index{0};
};

/// @brief What a model call produced.
struct Completion {
  std::string text;
  ModelCall call;
};

inline constexpr std::int32_t MAX_CALLS_PER_JOB = 64;
inline constexpr std::size_t MAX_CONCURRENT_MODEL_CALLS = 4;

/// @brief The one way a generation step asks a model for text.
///
/// The product never carries a vendor, endpoint, model id, region or key of its own (ADR 0028): an implementation
/// is handed the deployer's configuration, and a test hands it recorded responses instead.
class ModelClient {
 public:
  virtual ~ModelClient() = default;

  /// @brief Binds the job's organization before its calls, so a budgeted wrapper can charge every attempt.
  virtual void begin_job(std::string_view organization_id) { (void)organization_id; }

  /// @brief Sends @p prompt as the call numbered @p call_index.
  ///
  /// The caller reserves the index with reserve_call_index() before the call starts, so a step that asks several
  /// shards at once pins each call to the shard's own index instead of the order the threads reached the client.
  ///
  /// @param prompt The text this step sends.
  /// @param call_index The number this call carries in the job's call sequence, reserved before the call.
  /// @return The completion with its call facts, or the reason the call failed.
  [[nodiscard]] virtual Result<Completion> complete(std::string_view prompt, std::int32_t call_index) = 0;

  /// @brief Reserves the index the next call through this client carries.
  /// @return The next index of the job's call sequence, or the reason the client cannot make any call.
  [[nodiscard]] virtual auto reserve_call_index() -> Result<std::int32_t> = 0;

  /// @brief Sends @p prompt as the next call of the job: its index is reserved first.
  /// @param prompt The text this step sends.
  /// @return The completion with its call facts, or the reason the call failed.
  [[nodiscard]] auto complete(std::string_view prompt) -> Result<Completion> {
    const auto index = reserve_call_index();
    if (!index) {
      return std::unexpected(index.error());
    }
    if (*index < 0 || *index >= MAX_CALLS_PER_JOB) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "the job would make call " + std::to_string(*index + 1) +
                                             ", above the per-job cap of " +
                                             std::to_string(MAX_CALLS_PER_JOB) + " model call(s)"));
    }
    return complete(prompt, *index);
  }
};

/// How many times a call is sent before its failure is reported. A timeout or a dropped connection is a fault of
/// that attempt, and asking the identical question again is the recovery; the answer is never repaired or guessed.
inline constexpr std::size_t MAX_CALL_ATTEMPTS = 3;

/// @brief Sends @p prompt and asks again on a failed attempt, up to MAX_CALL_ATTEMPTS.
/// @param client The client the step was handed.
/// @param prompt The text this step sends.
/// @return The first successful completion, or the last failure once every attempt failed.
[[nodiscard]] auto ask_again(ModelClient& client, std::string_view prompt) -> Result<Completion>;

/// @brief Sends @p prompt as the call numbered @p call_index and asks again on a failed attempt, up to
/// MAX_CALL_ATTEMPTS.
///
/// The retries carry the same index: a call that never answered is one call of the job, not a second one.
///
/// @param client The client the step was handed.
/// @param prompt The text this step sends.
/// @param call_index The index the caller reserved before the call started.
/// @return The first successful completion, or the last failure once every attempt failed.
[[nodiscard]] auto ask_again(ModelClient& client, std::string_view prompt, std::int32_t call_index)
    -> Result<Completion>;

/// @brief Asks every prompt at once, each on its own reserved call index.
///
/// The indices are reserved in prompt order before any call starts, so each answer stays keyed to the prompt that
/// earned it; the completions come back in prompt order and the first refusal is reported in that order.
///
/// @param client The client the step was handed.
/// @param prompts The prompts this step sends, in the order whose answers it wants back.
/// @return One completion per prompt in prompt order, or the first refusal in prompt order.
[[nodiscard]] auto ask_all(ModelClient& client, const std::vector<std::string>& prompts)
    -> Result<std::vector<Completion>>;

/// @brief The model record an operator added and picked (ADR 0055): the endpoint, the protocol shape, the model id and the
/// sealed key, read from the database rather than from the process environment.
struct ModelRecord {
  std::string name;
  std::string base_url;
  std::string protocol;
  std::string model_id;
  std::string sealed_key;
  bool allow_insecure_loopback{false};
};

/// @brief Where the worker reads the operator's effective model record from: the control service boundary.
class ModelRecordSource {
 public:
  virtual ~ModelRecordSource() = default;

  /// @return The enabled default model record, or a refusal naming what an operator has to fix.
  [[nodiscard]] virtual auto effective_model() -> Result<ModelRecord> = 0;
};

/// @brief A client that answers from a recorded table, keyed by call order.
///
/// Every step's test runs through this: no network, no credential, and the same recording rules as the live
/// client, so a test cannot pass on a shape the product would not produce.
class RecordedClient final : public ModelClient {
 public:
  /// @param model_id The id the recording was made with, echoed into every call.
  /// @param prompt_version The prompt version the recording was made with.
  /// @param seed The seed the recording was made with.
  /// @param responses One response per call, in order.
  RecordedClient(std::string model_id, std::string prompt_version, std::int64_t seed,
                 std::vector<std::string> responses);

  using ModelClient::complete;
  [[nodiscard]] auto complete(std::string_view prompt, std::int32_t call_index) -> Result<Completion> override;
  [[nodiscard]] auto reserve_call_index() -> Result<std::int32_t> override;

  /// @return The prompt each call carried, at the call's own index, so a step's test can assert what it sent.
  [[nodiscard]] auto prompts() const -> const std::vector<std::string>& { return prompts_; }

 private:
  std::string model_id_;
  std::string prompt_version_;
  std::int64_t seed_{0};
  std::vector<std::string> responses_;
  std::vector<std::string> prompts_;
  std::atomic<std::int32_t> next_call_index_{0};
  mutable std::mutex lock_;
};

/// @brief Reads the effective model record from @p source: the enabled default.
///
/// @param source The control boundary the worker was handed.
/// @return The record, or a refusal that names what an operator has to do — no enabled model record, or a record whose
/// key this deployment cannot open.
[[nodiscard]] auto read_effective_model(ModelRecordSource& source) -> Result<ModelRecord>;

/// @brief Builds the client the record's protocol names.
///
/// The adapter is chosen from the record's own `protocol` value, so a second protocol is a new implementation and a row,
/// never a pipeline change. A protocol this build has no adapter for is refused by name, before any call is attempted.
///
/// @param record The effective record.
/// @param prompt_version The prompt version the deployment is running (ADR 0015 records it beside every artefact).
/// @param seed The seed every call of this job uses.
/// @return The client, or the reason no adapter could be built.
[[nodiscard]] auto make_model_client(const ModelRecord& record, std::string_view prompt_version, std::int64_t seed)
    -> Result<std::unique_ptr<ModelClient>>;

/// @brief A client that answers through the deployment's effective record: it reads the record on its first call, opens the
/// key with the deployment's sealer, and delegates to the adapter the record's protocol names.
///
/// The record is read at the call, not at process start, so an operator who disables the record stops the very next step
/// by name — the step that would have called it ends failed with that refusal attached — instead of needing a restart.
class RecordBackedClient final : public ModelClient {
 public:
  /// @param source The control boundary that yields the operator's effective model record.
  /// @param prompt_version The prompt version this deployment runs.
  /// @param seed The seed every call of a job shares.
  RecordBackedClient(std::shared_ptr<ModelRecordSource> source, std::string prompt_version,
                     std::int64_t seed);

  using ModelClient::complete;
  [[nodiscard]] auto complete(std::string_view prompt, std::int32_t call_index) -> Result<Completion> override;
  [[nodiscard]] auto reserve_call_index() -> Result<std::int32_t> override;

  /// @brief The same record, with its model replaced, for one stage that needs a different model.
  ///
  /// The address, the protocol and the sealed key stay the record's; only the model id changes, because a stage
  /// that needs an argument and a stage that needs strict JSON are not always served by the same model.
  [[nodiscard]] static auto with_model(const std::shared_ptr<ModelRecordSource>& source,
                                       const std::string& prompt_version, std::int64_t seed, std::string model_id)
      -> Result<std::unique_ptr<ModelClient>>;

 private:
  std::shared_ptr<ModelRecordSource> source_;
  std::string prompt_version_;
  std::int64_t seed_{0};
  std::atomic<std::int32_t> next_call_index_{0};
  std::mutex lock_;
  std::unique_ptr<ModelClient> adapter_;

  [[nodiscard]] auto adapter() -> Result<ModelClient*>;
};

/// @brief Builds the OpenAI-compatible chat adapter (generator/src/model_http.cpp).
///
/// @param record The effective record; its base address and model id become the request's URL and body fields.
/// @param key The unsealed key, handed over only by make_model_client.
/// @param prompt_version The prompt version, recorded beside every call.
/// @param seed The seed every call of this job uses.
/// @return The client, or the reason it could not be built.
[[nodiscard]] auto make_openai_chat_client(const ModelRecord& record, std::string_view key,
                                           std::string_view prompt_version, std::int64_t seed)
    -> Result<std::unique_ptr<ModelClient>>;

/// @brief The prompt set this binary carries, as one version string.
///
/// The prompts ship inside the build, so their version is a fact about the binary rather than a deployment's environment
/// (ADR 0028 keeps deployment facts out of the code and code facts out of the deployment). ADR 0015 records it beside
/// every call. Making it configurable would be a schema change and its own task, never a key added back here.
inline constexpr std::string_view PROMPT_VERSION = "v1";

/// @brief The protocol value this build speaks: an OpenAI-compatible chat completions endpoint.
inline constexpr std::string_view OPENAI_CHAT_PROTOCOL = "openai_chat";

}  // namespace cms::generate
