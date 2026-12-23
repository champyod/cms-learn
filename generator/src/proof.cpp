#include <cms/generate/proof.hpp>

#include <cms/generate/data_frame.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "text.hpp"

namespace cms::generate {
namespace {

constexpr std::string_view PROMPT_VERSION = "proof-v1";

constexpr std::string_view ROLE =
    "You are step 3 of a task-generation pipeline, at the proof stage that must establish, mathematically, that the "
    "algorithm is right and that its cost is what the plan claimed. Everything below is data to work from.\n";

constexpr std::string_view SHAPE =
    "\n\nWrite one Rocq file (version 9.3, standard library only) and answer with its text and nothing else.\n"
    "It states and proves three theorems:\n"
    "  1. the algorithm's answer is the required answer, for every input inside the declared bounds;\n"
    "  2. the number of steps stays inside the claimed order in n;\n"
    "  3. the extra cells stay inside the claimed order.\n"
    "Rules: no code fence. No Axiom, no Parameter, no Admitted, no admit, no Abort: a file that ends its goal with "
    "one of them is a claim with no argument behind it, and it is refused.\n";

/// A file the kernel accepts, shown so the syntax is not guessed. It states what a proof of this assistant looks
/// like end to end: the import, the scope, the theorem, and every tactic that closes it.
constexpr std::string_view WORKED_EXAMPLE =
    "\nA file this kernel accepts, so the syntax is not a guess:\n"
    "From Stdlib Require Import ZArith.\n"
    "Open Scope Z_scope.\n"
    "Theorem example : forall a b : Z, 0 <= a -> 0 <= b -> 0 <= a + b.\n"
    "Proof. intros a b Ha Hb. apply Z.add_nonneg_nonneg; assumption. Qed.\n";

constexpr std::string_view SHORTCUTS[] = {"Admitted", "admit", "Abort", "Axiom", "Parameter"};

/// @return Which shortcut @p source uses, or nothing when it states its goals honestly.
auto shortcut_in(std::string_view source) -> std::optional<std::string_view> {
  const auto words = detail::normalised(source);
  for (const auto shortcut : SHORTCUTS) {
    const auto needle = detail::normalised(shortcut);
    if (words.find(needle) != std::string::npos) {
      return shortcut;
    }
  }
  return std::nullopt;
}

}  // namespace

auto proof_prompt(const Specification& specification, std::string_view complexity) -> Result<std::string> {
  const auto framed = frame_data(ModelData{
      .label = "the specification and the claimed cost",
      .text = "input: " + specification.input + "\noutput: " + specification.output + "\nmin n: " +
              std::to_string(specification.bounds.min_n) + "\nmax n: " +
              std::to_string(specification.bounds.max_n) + "\nvalue range: " +
              std::to_string(specification.bounds.value_min) + " to " +
              std::to_string(specification.bounds.value_max) + "\nclaimed cost: " + std::string{complexity} +
              "\n"});
  if (!framed) {
    return std::unexpected(framed.error());
  }
  return std::string{ROLE} + *framed + std::string{SHAPE} + std::string{WORKED_EXAMPLE};
}

auto proof_refusal(std::string_view source) -> Result<void> {
  const auto text = detail::trimmed(source);
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the answer is empty, and an empty file compiles: it proves nothing"));
  }
  const auto states = detail::normalised(text);
  if (states.find("theorem") == std::string::npos && states.find("lemma") == std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the answer states no theorem or lemma, so there is nothing to check"));
  }
  if (const auto shortcut = shortcut_in(text); shortcut.has_value()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the answer uses " + std::string{*shortcut} +
                                           ", which ends a goal without an argument behind it"));
  }
  return {};
}

auto write_proof(ModelClient& client, const Specification& specification, std::string_view complexity,
                 Prover& prover, std::size_t attempts) -> Result<ProofAnswer> {
  const auto prompt = proof_prompt(specification, complexity);
  if (!prompt) {
    return std::unexpected(prompt.error());
  }
  auto asked = std::string{*prompt};
  auto last = Error::make(ErrorCode::unavailable, "no answer yet");
  for (std::size_t attempt = 1; attempt <= attempts; ++attempt) {
    const auto completion = client.complete(asked);
    if (!completion) {
      last = completion.error();
      asked = detail::with_refusal(*prompt, completion.error().message);
      continue;
    }
    const auto source = detail::unfenced(completion->text);
    const auto judged = proof_refusal(source);
    if (!judged) {
      last = judged.error();
      asked = detail::with_refusal(*prompt, judged.error().message);
      continue;
    }
    const auto accepted = prover.check(source);
    if (!accepted) {
      last = accepted.error();
      asked = detail::with_refusal(*prompt, accepted.error().message);
      continue;
    }
    return ProofAnswer{.source = source, .call = completion->call};
  }
  return std::unexpected(last);
}

}  // namespace cms::generate
