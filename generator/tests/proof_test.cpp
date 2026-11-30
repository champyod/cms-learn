#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <cms/generate/model.hpp>
#include <cms/generate/proof.hpp>
#include <memory>
#include <cms/generate/specification.hpp>

namespace {

constexpr std::string_view MODEL_ID = "proof-model";
constexpr std::string_view PROMPT_VERSION = "proof-v1";

constexpr std::string_view HONEST_PROOF = R"(From Stdlib Require Import ZArith.
Open Scope Z_scope.
Theorem best_is_the_maximum : forall a : list Z, a <> nil -> True.
Proof. intros. exact I. Qed.
)";

/// A prover that answers one verdict per call, in order, and remembers what it was asked.
class FailingProver final : public cms::generate::Prover {
 public:
  explicit FailingProver(std::string reason) : reason_(std::move(reason)) {}

  [[nodiscard]] auto check(std::string_view source) -> cms::Result<void> override {
    asked_.emplace_back(source);
    return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument, reason_));
  }

  [[nodiscard]] auto asked() const -> const std::vector<std::string>& { return asked_; }

 private:
  std::string reason_;
  std::vector<std::string> asked_;
};

class AcceptingProver final : public cms::generate::Prover {
 public:
  [[nodiscard]] auto check(std::string_view source) -> cms::Result<void> override {
    asked_.emplace_back(source);
    return {};
  }

  [[nodiscard]] auto asked() const -> const std::vector<std::string>& { return asked_; }

 private:
  std::vector<std::string> asked_;
};

auto specification() -> cms::generate::Specification {
  return cms::generate::Specification{.input = "n, then n signed integers",
                                      .output = "the largest slice sum",
                                      .bounds = cms::TaskBounds{.min_n = 1,
                                                                .max_n = 2000,
                                                                .value_min = -1000000000,
                                                                .value_max = 1000000000},
                                      .subtasks = {}};
}

auto client_with(std::vector<std::string> answers) -> cms::generate::RecordedClient {
  return cms::generate::RecordedClient{std::string{MODEL_ID}, std::string{PROMPT_VERSION}, 3,
                                       std::move(answers)};
}

}  // namespace

TEST_CASE("the proof prompt asks for three theorems and refuses a shortcut", "[generate]") {
  const auto prompt = cms::generate::proof_prompt(specification(), "O(n)");
  REQUIRE(prompt.has_value());
  CHECK(prompt->find("answer is the required answer") != std::string::npos);
  CHECK(prompt->find("number of steps stays inside the claimed order") != std::string::npos);
  CHECK(prompt->find("extra cells stay inside the claimed order") != std::string::npos);
  CHECK(prompt->find("O(n)") != std::string::npos);
  CHECK(prompt->find("no Admitted") != std::string::npos);
  CHECK(prompt->find("max n: 2000") != std::string::npos);
  // The syntax is shown, not guessed: the sample is a file the kernel accepts.
  CHECK(prompt->find("Theorem example") != std::string::npos);
}

TEST_CASE("an empty answer is refused as proving nothing", "[generate]") {
  const auto refused = cms::generate::proof_refusal("   \n  ");
  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("empty") != std::string::npos);
  CHECK(refused.error().message.find("proves nothing") != std::string::npos);
}

TEST_CASE("an answer that states no theorem is refused", "[generate]") {
  const auto refused = cms::generate::proof_refusal("Here is why the algorithm is correct, in prose.");
  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("states no theorem") != std::string::npos);
}

TEST_CASE("an answer that ends its goal with Admitted is refused", "[generate]") {
  const auto refused = cms::generate::proof_refusal(
      "Theorem t : forall n : nat, n = n.\nProof.\n  intros.\nAdmitted.\n");
  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("Admitted") != std::string::npos);
  CHECK(refused.error().message.find("without an argument behind it") != std::string::npos);
}

TEST_CASE("a proof the prover accepts is returned with the call that produced it", "[generate]") {
  auto client = client_with({std::string{HONEST_PROOF}});
  auto prover = AcceptingProver{};

  const auto written = cms::generate::write_proof(client, specification(), "O(n)", prover);

  REQUIRE(written.has_value());
  CHECK(written->source.find("Theorem best_is_the_maximum") != std::string::npos);
  CHECK(written->call.call_index == 0);
  CHECK(prover.asked().size() == 1);
  CHECK(client.prompts().size() == 1);
}

TEST_CASE("a proof the kernel refuses is asked again, carrying the reason", "[generate]") {
  auto client = client_with({std::string{HONEST_PROOF}, std::string{HONEST_PROOF}});
  auto prover = FailingProver{"the kernel refused: unknown tactic"};

  const auto written = cms::generate::write_proof(client, specification(), "O(n)", prover, 2);

  REQUIRE(!written.has_value());
  CHECK(written.error().message.find("unknown tactic") != std::string::npos);
  REQUIRE(client.prompts().size() == 2);
  CHECK(client.prompts()[0].find("Your previous answer was refused") == std::string::npos);
  CHECK(client.prompts()[1].find("unknown tactic") != std::string::npos);
}

TEST_CASE("a shortcut answer never reaches the prover", "[generate]") {
  auto client = client_with({"Theorem t : forall n : nat, n = n.\nAdmitted.", std::string{HONEST_PROOF}});
  auto prover = AcceptingProver{};

  const auto written = cms::generate::write_proof(client, specification(), "O(n)", prover, 2);

  REQUIRE(written.has_value());
  // One call reached the prover, and the refused answer was not it: a file that declares its goal is refused
  // before a kernel spends time on it.
  CHECK(prover.asked().size() == 1);
  CHECK(client.prompts().size() == 2);
  CHECK(client.prompts()[1].find("Admitted") != std::string::npos);
}

TEST_CASE("a prover command that exits zero accepts the file it was given", "[generate]") {
  auto prover = cms::generate::make_process_prover("/bin/true");
  const auto accepted = prover->check(std::string{HONEST_PROOF});
  REQUIRE(accepted.has_value());
}

TEST_CASE("a prover command that exits non-zero refuses, and says so", "[generate]") {
  auto prover = cms::generate::make_process_prover("/bin/false");
  const auto refused = prover->check(std::string{HONEST_PROOF});
  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("refused the proof") != std::string::npos);
}
