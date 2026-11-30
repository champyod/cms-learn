#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include <cms/error.hpp>
#include <cms/generate/model.hpp>
#include <cms/generate/specification.hpp>

namespace cms::generate {

/// @brief The proof stage's answer: the file the model wrote, and the call that produced it.
struct ProofAnswer {
  std::string source;
  ModelCall call;
};

/// @brief The thing that decides whether a proof file is a proof.
///
/// The check is the kernel's, and it runs somewhere else: a prover reads untrusted text a model wrote, so it must
/// not share a process with the worker that holds the model key. This port is how a step reaches it.
class Prover {
 public:
  virtual ~Prover() = default;

  /// @param source The proof file, exactly as the model wrote it.
  /// @return Success when the kernel accepts every goal in the file, or the reason it did not.
  [[nodiscard]] virtual Result<void> check(std::string_view source) = 0;
};

/// @brief The prompt the proof stage sends: the specification as framed data, and the three theorems to state.
///
/// The three are the ones a task needs before anyone reads its statement: the answer is right, the number of
/// steps stays inside the claimed order, and the extra cells stay inside the claimed order.
[[nodiscard]] auto proof_prompt(const Specification& specification, std::string_view complexity)
    -> Result<std::string>;

/// @brief Whether @p source is a proof at all, before any kernel sees it.
///
/// An empty file compiles: Rocq reports no error for a file that states nothing, so a verdict that only reads the
/// kernel's exit status counts emptiness as success. And a file can compile while ending its goal with `Admitted`,
/// which is a claim with no argument behind it. Both are refused here, and each names which one it found.
[[nodiscard]] auto proof_refusal(std::string_view source) -> Result<void>;

/// @brief Runs the proof stage: ask, judge the answer as a proof, hand it to the prover, and ask again on refusal.
///
/// @param client The model to ask.
/// @param specification What the proof is about.
/// @param complexity The order the plan claimed, which the time theorem has to match.
/// @param prover The kernel check, wherever it runs.
/// @param attempts How many answers at most; a refusal is carried into the next ask.
/// @return The accepted file, or the last refusal once every attempt failed.
[[nodiscard]] auto write_proof(ModelClient& client, const Specification& specification,
                               std::string_view complexity, Prover& prover, std::size_t attempts = 3)
    -> Result<ProofAnswer>;

/// @brief A prover that runs @p command in this worker's own environment, with the proof file appended to it.
///
/// The command is the deployment's, so the image that provides the proof assistant is the deployment's too.
[[nodiscard]] auto make_process_prover(std::string command) -> std::unique_ptr<Prover>;

}  // namespace cms::generate
