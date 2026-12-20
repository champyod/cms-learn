#include <cms/generate/model.hpp>

#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace cms::generate {

RecordedClient::RecordedClient(std::string model_id, std::string prompt_version, std::int64_t seed,
                               std::vector<std::string> responses)
    : model_id_(std::move(model_id)),
      prompt_version_(std::move(prompt_version)),
      seed_(seed),
      responses_(std::move(responses)) {}

auto RecordedClient::reserve_call_index() -> Result<std::int32_t> {
  return next_call_index_.fetch_add(1);
}

auto RecordedClient::complete(std::string_view prompt, std::int32_t call_index) -> Result<Completion> {
  {
    const auto lock = std::scoped_lock{lock_};
    if (prompts_.size() <= static_cast<std::size_t>(call_index)) {
      prompts_.resize(static_cast<std::size_t>(call_index) + 1);
    }
    prompts_[static_cast<std::size_t>(call_index)] = std::string{prompt};
  }
  if (static_cast<std::size_t>(call_index) >= responses_.size()) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "the recording holds " + std::to_string(responses_.size()) + " response(s) and this is call " +
            std::to_string(call_index + 1)));
  }
  return Completion{.text = responses_[static_cast<std::size_t>(call_index)],
                    .call = ModelCall{.model_id = model_id_,
                                      .prompt_version = prompt_version_,
                                      .seed = seed_,
                                      .call_index = call_index}};
}

}  // namespace cms::generate
