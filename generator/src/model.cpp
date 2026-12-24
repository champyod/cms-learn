#include <cms/generate/model.hpp>

#include <algorithm>
#include <cstddef>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/seal.hpp>

namespace cms::generate {

auto read_effective_model(ModelRecordSource& source) -> Result<ModelRecord> {
  return source.effective_model();
}

auto make_model_client(const ModelRecord& record, std::string_view prompt_version, std::int64_t seed)
    -> Result<std::unique_ptr<ModelClient>> {
  const auto sealer = seal::sealer();
  if (!sealer) {
    return std::unexpected(sealer.error());
  }
  // The key leaves the row only through this call: it is opened with the deployment's key and handed to the adapter, and
  // it never appears in a refusal or a log line.
  const auto key = sealer->unseal(record.sealed_key);
  if (!key) {
    return std::unexpected(Error::make(key.error().code,
                                       "the model record \"" + record.name + "\" cannot be used: " + key.error().message));
  }
  if (record.protocol == OPENAI_CHAT_PROTOCOL) {
    return make_openai_chat_client(record, *key, prompt_version, seed);
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                     "the model record \"" + record.name + "\" names the protocol \"" +
                                         record.protocol + "\", which this build has no adapter for"));
}

}  // namespace cms::generate

namespace cms::generate {

RecordBackedClient::RecordBackedClient(std::shared_ptr<ModelRecordSource> source,
                                       std::string prompt_version, std::int64_t seed)
    : source_(std::move(source)), prompt_version_(std::move(prompt_version)), seed_(seed) {}

auto RecordBackedClient::reserve_call_index() -> Result<std::int32_t> {
  return next_call_index_.fetch_add(1);
}

auto RecordBackedClient::adapter() -> Result<ModelClient*> {
  const auto lock = std::scoped_lock{lock_};
  if (adapter_ == nullptr) {
    const auto record = read_effective_model(*source_);
    if (!record) {
      return std::unexpected(record.error());
    }
    auto built = make_model_client(*record, prompt_version_, seed_);
    if (!built) {
      return std::unexpected(built.error());
    }
    adapter_ = std::move(*built);
  }
  return adapter_.get();
}

auto RecordBackedClient::complete(std::string_view prompt, std::int32_t call_index) -> Result<Completion> {
  const auto built = adapter();
  if (!built) {
    return std::unexpected(built.error());
  }
  return (*built)->complete(prompt, call_index);
}

namespace {

/// @brief Reads the effective record and replaces its model, keeping every other fact.
auto overridden_record(ModelRecordSource& source, std::string model_id) -> Result<ModelRecord> {
  const auto record = read_effective_model(source);
  if (!record) {
    return std::unexpected(record.error());
  }
  auto overridden = *record;
  overridden.model_id = std::move(model_id);
  return overridden;
}

}  // namespace

auto RecordBackedClient::with_model(const std::shared_ptr<ModelRecordSource>& source,
                                    const std::string& prompt_version, std::int64_t seed, std::string model_id)
    -> Result<std::unique_ptr<ModelClient>> {
  const auto record = overridden_record(*source, std::move(model_id));
  if (!record) {
    return std::unexpected(record.error());
  }
  auto built = make_model_client(*record, prompt_version, seed);
  if (!built) {
    return std::unexpected(built.error());
  }
  return std::move(*built);
}

auto ask_again(ModelClient& client, std::string_view prompt) -> Result<Completion> {
  const auto index = client.reserve_call_index();
  if (!index) {
    return std::unexpected(index.error());
  }
  return ask_again(client, prompt, *index);
}

auto ask_again(ModelClient& client, std::string_view prompt, std::int32_t call_index) -> Result<Completion> {
  if (call_index < 0 || call_index >= MAX_CALLS_PER_JOB) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "call index " + std::to_string(call_index) +
                                           " is outside the per-job cap of " +
                                           std::to_string(MAX_CALLS_PER_JOB) + " model call(s)"));
  }
  auto last = client.complete(prompt, call_index);
  for (std::size_t attempt = 1; !last && attempt < MAX_CALL_ATTEMPTS; ++attempt) {
    last = client.complete(prompt, call_index);
  }
  return last;
}

auto ask_all(ModelClient& client, const std::vector<std::string>& prompts) -> Result<std::vector<Completion>> {
  auto indices = std::vector<std::int32_t>{};
  indices.reserve(prompts.size());
  for (std::size_t at = 0; at < prompts.size(); ++at) {
    const auto index = client.reserve_call_index();
    if (!index) {
      return std::unexpected(index.error());
    }
    if (*index < 0 || *index >= MAX_CALLS_PER_JOB) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "the job would make call " + std::to_string(*index + 1) +
                                             ", above the per-job cap of " +
                                             std::to_string(MAX_CALLS_PER_JOB) + " model call(s)"));
    }
    indices.push_back(*index);
  }
  auto completions = std::vector<Completion>{};
  completions.reserve(prompts.size());
  for (auto base = std::size_t{0}; base < prompts.size(); base += MAX_CONCURRENT_MODEL_CALLS) {
    auto answers = std::vector<std::future<Result<Completion>>>{};
    const auto end = std::min(prompts.size(), base + MAX_CONCURRENT_MODEL_CALLS);
    answers.reserve(end - base);
    for (auto at = base; at < end; ++at) {
      answers.push_back(std::async(std::launch::async, [&client, prompt = prompts[at], index = indices[at]] {
        return ask_again(client, prompt, index);
      }));
    }
    for (auto& answer : answers) {
      auto completion = answer.get();
      if (!completion) {
        return std::unexpected(completion.error());
      }
      completions.push_back(std::move(*completion));
    }
  }
  return completions;
}

}  // namespace cms::generate
