// The model interface and its recorded stub: every step's test runs through these, with no network and no
// credential, and every artefact must carry the call it came from (model id, prompt version, seed, call index).

#include <cms/generate/config.hpp>
#include <cms/generate/control_client.hpp>
#include <cms/generate/model.hpp>
#include <cms/seal.hpp>

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <memory>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <cms/testing/scratch_directory.hpp>

namespace {

auto lookup_from(std::map<std::string, std::string> values)
    -> std::function<std::string(std::string_view)> {
  return [values = std::move(values)](std::string_view name) {
    const auto found = values.find(std::string{name});
    return found == values.end() ? std::string{} : found->second;
  };
}

constexpr auto TEST_SEAL_KEY = std::string_view{"0123456789abcdef0123456789abcdef"};
constexpr auto OTHER_SEAL_KEY = std::string_view{"fedcba9876543210fedcba9876543210"};

/// @return @p plaintext sealed with @p key, the way the control plane writes it.
auto sealed(std::string_view key, std::string_view plaintext) -> std::string {
  const auto sealer = cms::seal::Sealer::from_key(key);
  REQUIRE(sealer.has_value());
  const auto value = sealer->seal(plaintext);
  REQUIRE(value.has_value());
  return *value;
}

}  // namespace

TEST_CASE("the recorded client answers in order and records each call", "[generate]") {
  auto client = cms::generate::RecordedClient{"deployer-model", "prompt-v3", 4242,
                                              {"first answer", "second answer"}};

  const auto first = client.complete("plan please");
  REQUIRE(first.has_value());
  CHECK(first->text == "first answer");
  CHECK(first->call.model_id == "deployer-model");
  CHECK(first->call.prompt_version == "prompt-v3");
  CHECK(first->call.seed == 4242);
  CHECK(first->call.call_index == 0);

  const auto second = client.complete("judge please");
  REQUIRE(second.has_value());
  CHECK(second->call.call_index == 1);
  CHECK(client.prompts().size() == 2);
  CHECK(client.prompts().front() == "plan please");
}

TEST_CASE("a recording that runs out is a refusal, not an empty completion", "[generate]") {
  auto client = cms::generate::RecordedClient{"m", "v", 1, {"only"}};
  REQUIRE(client.complete("one").has_value());
  const auto exhausted = client.complete("two");
  REQUIRE(!exhausted.has_value());
  CHECK(exhausted.error().message.find("recording holds 1") != std::string::npos);
}

TEST_CASE("the worker's configuration names every missing key and no value", "[generate]") {
  const auto scratch = cms::testing::scratch_directory("generator-config");
  std::filesystem::create_directories(scratch);
  const auto seal_file = scratch / "generator_seal_key";
  {
    auto file = std::ofstream{seal_file};
    file << "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n";
  }
  const auto seal_path = seal_file.string();
  const auto nothing = cms::generate::read_model_config(lookup_from({}));
  REQUIRE(!nothing.has_value());
  const auto& message = nothing.error().message;
  CHECK(message.find("CMS_MODEL_ENDPOINT") == std::string::npos);
  CHECK(message.find("CMS_MODEL_ID") == std::string::npos);
  CHECK(message.find("CMS_MODEL_KEY") == std::string::npos);
  CHECK(message.find("DATABASE_URL") != std::string::npos);
  CHECK(message.find("CMS_S3_ENDPOINT") != std::string::npos);
  CHECK(message.find("AWS_ACCESS_KEY_ID") != std::string::npos);
  CHECK(message.find("CMS_CONTENT_ROOT") != std::string::npos);
  CHECK(message.find("CMS_GENERATOR_COMMIT") != std::string::npos);
  CHECK(message.find("CMS_GENERATOR_SEAL_KEY_FILE") != std::string::npos);

  const auto partial = cms::generate::read_model_config(
      lookup_from({{"DATABASE_URL", "postgres://x"},
                   {"AWS_SECRET_ACCESS_KEY", "secret-that-must-not-appear"}}));
  REQUIRE(!partial.has_value());
  CHECK(partial.error().message.find("CMS_S3_ENDPOINT") != std::string::npos);
  CHECK(partial.error().message.find("secret-that-must-not-appear") == std::string::npos);

  const auto complete = cms::generate::read_model_config(
      lookup_from({{"CMS_SERVICE", "generator"},
                   {"DATABASE_URL", "postgres://x?sslmode=verify-full&sslrootcert=/var/lib/cms-learn/tls/current/ca.crt"},
                   {"CMS_BANK_ENDPOINT", "https://bank.example.invalid"},
                   {"CMS_CONTROL_ENDPOINT", "https://control.example.invalid"},
                   {"CMS_AUTH_ENDPOINT", "https://auth.example.invalid"},
                   {"CMS_S3_ENDPOINT", "https://store.example.invalid"},
                   {"CMS_S3_CA_FILE", "/var/lib/cms-learn/tls/current/ca.crt"},
                   {"CMS_S3_REGION", "us-east-1"},
                   {"CMS_S3_BUCKET", "b"},
                   {"AWS_ACCESS_KEY_ID", "a"},
                   {"AWS_SECRET_ACCESS_KEY", "s"},
                   {"CMS_CONTENT_ROOT", "/content"},
                   {"CMS_GENERATOR_COMMIT", "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678"},
                   {"CMS_GENERATOR_SEAL_KEY_FILE", seal_path},
                   {"CMS_NATS_URL", "tls://nats:4222"},
                   {"CMS_NATS_CA_FILE", "/var/lib/cms-learn/tls/current/ca.crt"},
                   {"CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG", "64"}}));
  REQUIRE(complete.has_value());
  CHECK(complete->store_bucket == "b");
  CHECK(complete->store_ca_file == "/var/lib/cms-learn/tls/current/ca.crt");
  CHECK(complete->content_root == "/content");
  CHECK(complete->bank_endpoint == "https://bank.example.invalid");
  CHECK(complete->control_endpoint == "https://control.example.invalid");
  CHECK(complete->nats_url == "tls://nats:4222");
  CHECK(complete->commit_id == "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678");
  CHECK(complete->seal_key.size() == 32);
  CHECK(complete->llm_budget_per_org == 64);

  auto missing_budget = std::map<std::string, std::string>{
      {"CMS_SERVICE", "generator"},
      {"DATABASE_URL", "postgres://x"},
      {"CMS_S3_ENDPOINT", "https://store.example.invalid"},
      {"CMS_S3_REGION", "us-east-1"},
      {"CMS_S3_BUCKET", "b"},
      {"AWS_ACCESS_KEY_ID", "a"},
      {"AWS_SECRET_ACCESS_KEY", "s"},
      {"CMS_CONTENT_ROOT", "/content"},
      {"CMS_GENERATOR_COMMIT", "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678"},
      {"CMS_NATS_URL", "tls://nats:4222"},
      {"CMS_GENERATOR_SEAL_KEY_FILE", seal_path}};
  const auto missing_cap = cms::generate::read_model_config(lookup_from(missing_budget));
  REQUIRE(!missing_cap.has_value());
  CHECK(missing_cap.error().message.find("CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG") != std::string::npos);
  missing_budget["CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG"] = "0";
  const auto zero_cap = cms::generate::read_model_config(lookup_from(missing_budget));
  REQUIRE(!zero_cap.has_value());
  CHECK(zero_cap.error().message.find("CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG") != std::string::npos);
  CHECK(zero_cap.error().message.find("positive") != std::string::npos);

  auto legacy = missing_budget;
  legacy["CMSLEARN_DATABASE_URL"] = "postgres://legacy";
  legacy["CMSLEARN_SEAL_KEY"] = "0123456789abcdef0123456789abcdef";
  legacy["CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG"] = "1";
  const auto legacy_config = cms::generate::read_model_config(lookup_from(legacy));
  REQUIRE(legacy_config.has_value());
  CHECK(legacy_config->database_url == "postgres://x");
  CHECK(legacy_config->execution_mode == cms::generate::ExecutionMode::delegate);
  CHECK(legacy_config->seal_key.size() == 32);

  auto local_mode = missing_budget;
  local_mode["CMS_GENERATOR_EXECUTION_MODE"] = "local";
  local_mode["CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG"] = "1";
  const auto configured_local = cms::generate::read_model_config(lookup_from(local_mode));
  REQUIRE(configured_local.has_value());
  CHECK(configured_local->execution_mode == cms::generate::ExecutionMode::local);

  auto no_seal_file = missing_budget;
  no_seal_file.erase("CMS_GENERATOR_SEAL_KEY_FILE");
  no_seal_file["CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG"] = "1";
  no_seal_file["CMSLEARN_SEAL_KEY"] = "0123456789abcdef0123456789abcdef";
  const auto missing_seal = cms::generate::read_model_config(lookup_from(no_seal_file));
  REQUIRE(!missing_seal.has_value());
  CHECK(missing_seal.error().message.find("CMS_GENERATOR_SEAL_KEY_FILE") != std::string::npos);
}

TEST_CASE("the effective model record comes through the control boundary", "[generate]") {
  REQUIRE(cms::seal::configure(TEST_SEAL_KEY).has_value());
  auto control = cms::generate::MemoryControlClient{};
  control.set_model(cms::generate::ModelRecord{.name = "first",
                                               .base_url = "https://model.invalid/v1",
                                               .protocol = "openai_chat",
                                               .model_id = "m-1",
                                               .sealed_key = sealed(TEST_SEAL_KEY, "first-key")});

  const auto first = cms::generate::read_effective_model(control);
  REQUIRE(first.has_value());
  CHECK(first->name == "first");
  CHECK(first->model_id == "m-1");

  control.set_model(cms::generate::ModelRecord{.name = "second",
                                               .base_url = "https://other.invalid/v1",
                                               .protocol = "openai_chat",
                                               .model_id = "m-2",
                                               .sealed_key = sealed(TEST_SEAL_KEY, "second-key")});

  const auto second = cms::generate::read_effective_model(control);
  REQUIRE(second.has_value());
  CHECK(second->name == "second");
  CHECK(second->model_id == "m-2");
  CHECK(second->base_url == "https://other.invalid/v1");

  const auto client = cms::generate::make_model_client(*second, "prompt-v1", 7);
  REQUIRE(client.has_value());
}

TEST_CASE("an empty record is refused by name, and so is a protocol this build has no adapter for", "[generate]") {
  REQUIRE(cms::seal::configure(TEST_SEAL_KEY).has_value());
  auto control = cms::generate::MemoryControlClient{};

  const auto none = cms::generate::read_effective_model(control);
  REQUIRE(!none.has_value());
  CHECK(none.error().message.find("no enabled model record") != std::string::npos);
  CHECK(none.error().code == cms::ErrorCode::not_found);

  const auto stranger = cms::generate::ModelRecord{.name = "stranger",
                                                   .base_url = "https://model.invalid/v1",
                                                   .protocol = "anthropic_messages",
                                                   .model_id = "m",
                                                   .sealed_key = sealed(TEST_SEAL_KEY, "the-key")};
  const auto client = cms::generate::make_model_client(stranger, "prompt-v1", 1);
  REQUIRE(!client.has_value());
  CHECK(client.error().message.find("anthropic_messages") != std::string::npos);
  CHECK(client.error().message.find("no adapter") != std::string::npos);
  CHECK(client.error().message.find("the-key") == std::string::npos);
}

TEST_CASE("a record sealed with another deployment's key is refused by name", "[generate]") {
  REQUIRE(cms::seal::configure(TEST_SEAL_KEY).has_value());
  auto control = cms::generate::MemoryControlClient{};
  control.set_model(cms::generate::ModelRecord{.name = "foreign",
                                               .base_url = "https://model.invalid/v1",
                                               .protocol = "openai_chat",
                                               .model_id = "m",
                                               .sealed_key = sealed(OTHER_SEAL_KEY, "not-our-key")});

  const auto record = cms::generate::read_effective_model(control);
  REQUIRE(record.has_value());
  const auto client = cms::generate::make_model_client(*record, "prompt-v1", 1);
  REQUIRE(!client.has_value());
  CHECK(client.error().message.find("foreign") != std::string::npos);
  CHECK(client.error().message.find("cannot be opened") != std::string::npos);
  CHECK(client.error().message.find("not-our-key") == std::string::npos);
}

TEST_CASE("a configured proof model that cannot be resolved is reported instead of falling back", "[generate]") {
  REQUIRE(cms::seal::configure(TEST_SEAL_KEY).has_value());
  auto control = std::make_shared<cms::generate::MemoryControlClient>();
  const auto missing = cms::generate::RecordBackedClient::with_model(control, "prompt-v1", 7, "proof-model");
  REQUIRE(!missing.has_value());
  CHECK(missing.error().message.find("no enabled model record") != std::string::npos);

  control->set_model(cms::generate::ModelRecord{.name = "proof-record",
                                                .base_url = "https://model.invalid/v1",
                                                .protocol = "openai_chat",
                                                .model_id = "main-model",
                                                .sealed_key = sealed(TEST_SEAL_KEY, "proof-key")});
  const auto resolved = cms::generate::RecordBackedClient::with_model(control, "prompt-v1", 7, "proof-model");
  REQUIRE(resolved.has_value());
  CHECK(*resolved != nullptr);
}
