#include <cms/generate/daemon_config.hpp>
#include <cms/generate/executor.hpp>
#include <cms/generate/grpc_mapping.hpp>
#include <cms/generate/nats_wire.hpp>
#include <cms/generate/seal_key.hpp>
#include <cms/generate/specification.hpp>
#include <cms/generate/transport.hpp>
#include <cms/seal.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sys/stat.h>

#include <cms/testing/scratch_directory.hpp>

namespace {

auto lookup_from(std::map<std::string, std::string> values)
    -> std::function<std::string(std::string_view)> {
  return [values = std::move(values)](std::string_view name) {
    const auto found = values.find(std::string{name});
    return found == values.end() ? std::string{} : found->second;
  };
}

auto make_worker(const std::filesystem::path& path, std::string_view body,
                 mode_t mode = 0755) -> std::filesystem::path {
  std::filesystem::create_directories(path.parent_path());
  auto file = std::ofstream{path};
  file << body;
  file.close();
  REQUIRE(::chmod(path.c_str(), mode) == 0);
  return path;
}

auto daemon_values(std::string worker) -> std::map<std::string, std::string> {
  return {
      {"CMS_GENERATOR_WORKER", std::move(worker)},
      {"CMS_GENERATOR_MAX_CONCURRENT_JOBS", "2"},
      {"CMS_GENERATOR_MAX_CONCURRENT_PER_ORG", "1"},
      {"CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG", "10"},
  };
}

}  // namespace

TEST_CASE("the daemon config names every missing or invalid key and validates the worker command",
          "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-config");
  const auto worker = make_worker(scratch / "cms_generate", "#!/bin/sh\nexit 0\n");

  const auto nothing = cms::generate::read_daemon_config(lookup_from({}));
  REQUIRE(!nothing.has_value());
  CHECK(nothing.error().message.find("CMS_GENERATOR_WORKER") != std::string::npos);
  CHECK(nothing.error().message.find("CMS_GENERATOR_MAX_CONCURRENT_JOBS") != std::string::npos);
  CHECK(nothing.error().message.find("CMS_GENERATOR_MAX_CONCURRENT_PER_ORG") != std::string::npos);

  auto missing_budget = daemon_values(worker.string());
  missing_budget.erase("CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG");
  const auto budget = cms::generate::read_daemon_config(lookup_from(missing_budget));
  REQUIRE(!budget.has_value());
  CHECK(budget.error().message.find("CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG") != std::string::npos);

  const auto defaults = cms::generate::read_daemon_config(lookup_from(daemon_values(worker.string())));
  REQUIRE(defaults.has_value());
  CHECK(defaults->worker_path == worker.string());
  CHECK(defaults->max_concurrent == 2);
  CHECK(defaults->max_concurrent_per_org == 1);
  CHECK(defaults->max_llm_calls_per_org == 10);
  CHECK(defaults->db_max_connections == 8);
  CHECK(defaults->cancel_grace == std::chrono::milliseconds{10000});
  CHECK(defaults->ready_file == std::string{cms::generate::DEFAULT_READY_FILE});

  auto overridden = daemon_values(worker.string());
  overridden["CMS_GENERATOR_READY_FILE"] = (scratch / "custom-ready").string();
  overridden["CMS_GENERATOR_CANCEL_GRACE_MS"] = "1500";
  overridden["CMS_GENERATOR_DB_MAX_CONNECTIONS"] = "12";
  const auto configured = cms::generate::read_daemon_config(lookup_from(overridden));
  REQUIRE(configured.has_value());
  CHECK(configured->ready_file == (scratch / "custom-ready").string());
  CHECK(configured->cancel_grace == std::chrono::milliseconds{1500});
  CHECK(configured->db_max_connections == 12);

  auto absent = daemon_values((scratch / "absent").string());
  const auto missing_worker = cms::generate::read_daemon_config(lookup_from(absent));
  REQUIRE(!missing_worker.has_value());
  CHECK(missing_worker.error().message.find("CMS_GENERATOR_WORKER") != std::string::npos);
  CHECK(missing_worker.error().message.find("does not exist") != std::string::npos);

  const auto plain = make_worker(scratch / "plain.txt", "not executable\n", 0644);
  auto plain_values = daemon_values(plain.string());
  const auto not_executable = cms::generate::read_daemon_config(lookup_from(plain_values));
  REQUIRE(!not_executable.has_value());
  CHECK(not_executable.error().message.find("not executable") != std::string::npos);

  auto directory_values = daemon_values(scratch.string());
  const auto not_a_file = cms::generate::read_daemon_config(lookup_from(directory_values));
  REQUIRE(!not_a_file.has_value());
  CHECK(not_a_file.error().message.find("not a regular file") != std::string::npos);
}

TEST_CASE("the ready marker is written and removed at the daemon's path", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-ready-marker");
  std::filesystem::create_directories(scratch);
  const auto marker = scratch / "generator-ready";
  REQUIRE(cms::generate::remove_ready_marker(marker.string()).has_value());
  REQUIRE(cms::generate::write_ready_marker(marker.string()).has_value());
  REQUIRE(std::filesystem::exists(marker));
  CHECK(cms::generate::remove_ready_marker(marker.string()).has_value());
  CHECK(!std::filesystem::exists(marker));
  const auto missing_directory = cms::generate::write_ready_marker((scratch / "gone" / "ready").string());
  REQUIRE(!missing_directory.has_value());
  CHECK(missing_directory.error().message.find("ready") != std::string::npos);
}

TEST_CASE("NATS URLs parse userinfo, IPv6 and default ports and refuse malformed forms", "[nats]") {
  const auto plain = cms::generate::parse_nats_url("nats://nats:4222", "cms-generator-daemon");
  REQUIRE(plain.has_value());
  CHECK(plain->host == "nats");
  CHECK(plain->port == "4222");
  CHECK(plain->client_name == "cms-generator-daemon");
  CHECK(plain->username.empty());

  const auto credentials = cms::generate::parse_nats_url("nats://user:secret@nats:4333");
  REQUIRE(credentials.has_value());
  CHECK(credentials->username == "user");
  CHECK(credentials->password == "secret");
  CHECK(credentials->port == "4333");

  const auto default_port = cms::generate::parse_nats_url("nats://nats");
  REQUIRE(default_port.has_value());
  CHECK(default_port->port == "4222");

  const auto ipv6 = cms::generate::parse_nats_url("nats://[::1]:4222");
  REQUIRE(ipv6.has_value());
  CHECK(ipv6->host == "::1");
  CHECK(ipv6->port == "4222");

  const auto tls = cms::generate::parse_nats_url("tls://nats:4222");
  REQUIRE(tls.has_value());
  CHECK(tls->tls_enabled);
  CHECK(tls->host == "nats");
  CHECK(!plain->tls_enabled);

  CHECK(!cms::generate::parse_nats_url("http://nats:4222").has_value());
  CHECK(!cms::generate::parse_nats_url("nats://user@nats:4222").has_value());
  CHECK(!cms::generate::parse_nats_url("nats://nats:70000").has_value());
  CHECK(!cms::generate::parse_nats_url("nats://nats:4222/path").has_value());
}

TEST_CASE("NATS frame parsing handles MSG, HMSG headers and control lines", "[nats]") {
  auto reader = cms::generate::NatsFrameReader{};
  reader.append("INFO {\"headers\":true}\r\nPING\r\nPONG\r\n");
  const auto info = reader.next();
  REQUIRE(info.has_value());
  CHECK((*info)->kind == cms::generate::NatsFrameKind::info);
  const auto ping = reader.next();
  REQUIRE(ping.has_value());
  CHECK((*ping)->kind == cms::generate::NatsFrameKind::ping);
  const auto pong = reader.next();
  REQUIRE(pong.has_value());
  CHECK((*pong)->kind == cms::generate::NatsFrameKind::pong);
  CHECK(!reader.next().has_value());

  const auto hmsg = std::string{
      "HMSG cms.generator.jobs.run 1 $JS.ACK.CMS_GENERATOR_JOBS.generator-daemon.1 33 38\r\n"
      "NATS/1.0\r\ntraceparent: 00-abc\r\n\r\nhello\r\n"};
  reader.append(hmsg);
  const auto message = reader.next();
  REQUIRE(message.has_value());
  CHECK((*message)->kind == cms::generate::NatsFrameKind::hmsg);
  CHECK((*message)->subject == "cms.generator.jobs.run");
  CHECK((*message)->sid == "1");
  CHECK((*message)->reply == "$JS.ACK.CMS_GENERATOR_JOBS.generator-daemon.1");
  CHECK((*message)->headers.size() == 1);
  CHECK((*message)->headers.front().first == "traceparent");
  CHECK((*message)->headers.front().second == "00-abc");
  CHECK((*message)->payload == "hello");

  reader.append("MSG cms.dlq.generator.jobs 1 4\r\nbody\r\n");
  const auto plain = reader.next();
  REQUIRE(plain.has_value());
  CHECK((*plain)->kind == cms::generate::NatsFrameKind::msg);
  CHECK((*plain)->payload == "body");

  reader.append("HMSG partial 1 10 20\r\nNATS/1.0\r\n");
  CHECK(!reader.next().has_value());
}

TEST_CASE("NATS encoders carry headers and consumer settings", "[nats]") {
  const auto headers = std::vector<std::pair<std::string, std::string>>{
      {"Nats-Msg-Id", "msg-1"},
      {"traceparent", "00-abc"},
      {"x-request-id", "req-1"},
      {"x-cms-proto-type", "cms.v1.GeneratorJobCommand"},
  };
  const auto hpub = cms::generate::encode_hpub("cms.generator.jobs.run", headers, "payload");
  REQUIRE(hpub.has_value());
  CHECK(hpub->starts_with("HPUB cms.generator.jobs.run "));
  CHECK(hpub->find("Nats-Msg-Id: msg-1\r\n") != std::string::npos);
  CHECK(hpub->ends_with("payload\r\n"));
  CHECK(!cms::generate::encode_hpub("bad subject", headers, "x").has_value());

  const auto ack = cms::generate::encode_ack("$JS.ACK.s.c.1", "+ACK");
  CHECK(ack == "PUB $JS.ACK.s.c.1 4\r\n+ACK\r\n");

  const auto connect = cms::generate::encode_connect(cms::generate::NatsConfig{
      .host = "nats", .username = "u", .password = "p", .client_name = "cms-generator-daemon"});
  CHECK(connect.starts_with("CONNECT {"));
  CHECK(connect.find("\"name\":\"cms-generator-daemon\"") != std::string::npos);
  CHECK(connect.find("\"user\":\"u\",\"pass\":\"p\"") != std::string::npos);
  CHECK(connect.find("\"tls_required\":false") != std::string::npos);
  const auto tls_connect = cms::generate::encode_connect(cms::generate::NatsConfig{
      .host = "nats", .client_name = "cms-generator-daemon", .tls_enabled = true});
  CHECK(tls_connect.find("\"tls_required\":true") != std::string::npos);

  const auto create = cms::generate::build_consumer_create_request(cms::generate::JetStreamConsumerSpec{
      .stream = "CMS_GENERATOR_CANCEL",
      .durable = "generator-cancel-replica1",
      .filter_subject = "cms.generator.cancel.*",
      .deliver_policy = "new",
      .ack_wait_ns = 10'000'000'000LL,
      .max_deliver = 5,
      .max_ack_pending = 64,
  });
  CHECK(create.subject == "$JS.API.CONSUMER.DURABLE.CREATE.CMS_GENERATOR_CANCEL.generator-cancel-replica1");
  CHECK(create.payload.find("\"stream_name\":\"CMS_GENERATOR_CANCEL\"") != std::string::npos);
  CHECK(create.payload.find("\"durable_name\":\"generator-cancel-replica1\"") != std::string::npos);
  CHECK(create.payload.find("\"deliver_policy\":\"new\"") != std::string::npos);
  CHECK(create.payload.find("\"ack_wait\":10000000000") != std::string::npos);
  CHECK(create.payload.find("\"max_deliver\":5") != std::string::npos);
  CHECK(create.payload.find("\"max_ack_pending\":64") != std::string::npos);
  CHECK(create.payload.find("\"filter_subject\":\"cms.generator.cancel.*\"") != std::string::npos);
}

TEST_CASE("gRPC mappings use the GetTask and snapshot fields", "[proto]") {
  auto detail = cms::v1::TaskDetail{};
  detail.mutable_summary()->mutable_ref()->set_task_id("range-sum-query");
  detail.mutable_summary()->mutable_ref()->set_task_version(3);
  detail.mutable_summary()->set_difficulty(900);
  detail.mutable_summary()->add_topic_ids("prefix-sums");
  detail.add_language_tokens("cpp20");
  detail.set_time_limit_ms(1000);
  detail.set_memory_used_limit_mb(256);
  detail.set_memory_reserved_limit_mb(512);
  detail.set_content_hash_sha256(std::string(64, 'a'));
  detail.add_subtasks()->set_position(1);
  detail.add_subtasks()->set_position(2);
  const auto facts = cms::generate::task_facts_from_detail(detail);
  REQUIRE(facts.has_value());
  CHECK(facts->task_id == "range-sum-query");
  CHECK(facts->task_version == 3);
  CHECK(facts->difficulty == 900);
  CHECK(facts->topics == std::vector<std::string>{"prefix-sums"});
  CHECK(facts->languages == std::vector<std::string>{"cpp20"});
  CHECK(facts->time_limit_ms == 1000);
  CHECK(facts->memory_used_limit_mb == 256);
  CHECK(facts->memory_reserved_limit_mb == 512);
  CHECK(facts->content_hash == std::string(64, 'a'));
  CHECK(facts->subtasks == std::vector<std::int32_t>{1, 2});

  const auto empty = cms::generate::task_facts_from_detail(cms::v1::TaskDetail{});
  REQUIRE(!empty.has_value());
  CHECK(empty.error().code == cms::ErrorCode::unavailable);

  auto response = cms::v1::GetActiveSnapshotResponse{};
  response.set_active_version(7);
  response.set_snapshot_digest_sha256(std::string(64, 'b'));
  auto* setting = response.add_settings();
  setting->set_key("judge.time_limit_ms");
  setting->set_value_json("1500");
  setting->set_tier(cms::v1::SETTING_TIER_OPERATOR);
  setting->set_hot_reloadable(true);
  const auto snapshot = cms::generate::active_snapshot_from_proto(response);
  CHECK(snapshot.active_version == 7);
  CHECK(snapshot.snapshot_digest_sha256 == std::string(64, 'b'));
  REQUIRE(snapshot.settings.size() == 1);
  CHECK(snapshot.settings.front().key == "judge.time_limit_ms");
  CHECK(snapshot.settings.front().value_json == "1500");
  CHECK(snapshot.settings.front().hot_reloadable);

  REQUIRE(cms::generate::certification_outcome_to_proto("verified").has_value());
  const auto failed = cms::generate::certification_outcome_to_proto("failed");
  REQUIRE(failed.has_value());
  CHECK(*failed == cms::v1::CERTIFICATION_OUTCOME_FAILED);
  CHECK(!cms::generate::certification_outcome_to_proto("pending").has_value());
  CHECK(cms::generate::certification_outcome_name(cms::v1::CERTIFICATION_OUTCOME_VERIFIED) ==
        "verified");
  CHECK(cms::generate::certification_outcome_name(cms::v1::CERTIFICATION_OUTCOME_FAILED) ==
        "failed");
  CHECK(cms::generate::certification_outcome_name(cms::v1::CERTIFICATION_OUTCOME_PENDING) ==
        "pending");
}

TEST_CASE("the seal key file accepts 64 hex, 32 raw bytes and base64 of 32 bytes", "[generate]") {
  const auto scratch = cms::testing::scratch_directory("generator-seal-key");
  std::filesystem::create_directories(scratch);
  auto write = [&scratch](std::string_view name, std::string_view body) {
    const auto path = scratch / name;
    auto file = std::ofstream{path, std::ios::binary};
    file << body;
    file.close();
    return path;
  };
  const auto hex = cms::generate::read_seal_key_file(
      write("hex", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n").string(),
      "CMS_GENERATOR_SEAL_KEY_FILE");
  REQUIRE(hex.has_value());
  CHECK(hex->size() == 32);
  REQUIRE(cms::seal::Sealer::from_key(*hex).has_value());
  const auto raw = cms::generate::read_seal_key_file(
      write("raw", "0123456789abcdef0123456789abcdef").string(), "CMS_GENERATOR_SEAL_KEY_FILE");
  REQUIRE(raw.has_value());
  CHECK(*raw == "0123456789abcdef0123456789abcdef");
  const auto base64 = cms::generate::read_seal_key_file(
      write("b64", "AQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQE=\n").string(),
      "CMS_GENERATOR_SEAL_KEY_FILE");
  REQUIRE(base64.has_value());
  CHECK(base64->size() == 32);
  CHECK(base64->front() == '\1');
  const auto bad = cms::generate::read_seal_key_file(
      write("bad", "short\n").string(), "CMS_GENERATOR_SEAL_KEY_FILE");
  REQUIRE(!bad.has_value());
  CHECK(bad.error().message.find("CMS_GENERATOR_SEAL_KEY_FILE") != std::string::npos);
  const auto missing = cms::generate::read_seal_key_file((scratch / "absent").string(),
                                                         "CMS_GENERATOR_SEAL_KEY_FILE");
  REQUIRE(!missing.has_value());
  CHECK(missing.error().message.find("CMS_GENERATOR_SEAL_KEY_FILE") != std::string::npos);
}

TEST_CASE("the generator transports refuse missing configuration and parse a NATS URL", "[transport]") {
  const auto bank = cms::generate::make_bank_client(cms::generate::ModelConfig{});
  REQUIRE(!bank.has_value());
  CHECK(bank.error().message.find("CMS_BANK_ENDPOINT") != std::string::npos);

  auto with_bank = cms::generate::ModelConfig{};
  with_bank.bank_endpoint = "https://bank:8443";
  const auto auth = cms::generate::make_bank_client(with_bank);
  REQUIRE(!auth.has_value());
  CHECK(auth.error().message.find("CMS_AUTH_ENDPOINT") != std::string::npos);

  const auto control = cms::generate::make_control_client(cms::generate::ModelConfig{});
  REQUIRE(!control.has_value());
  CHECK(control.error().message.find("CMS_CONTROL_ENDPOINT") != std::string::npos);

  const auto no_nats = cms::generate::make_generator_transport(cms::generate::ModelConfig{});
  REQUIRE(!no_nats.has_value());
  CHECK(no_nats.error().message.find("DATABASE_URL") != std::string::npos);

  auto bad_url = cms::generate::ModelConfig{};
  bad_url.database_url = "postgres://x";
  bad_url.nats_url = "http://nats:4222";
  const auto refused = cms::generate::make_generator_transport(bad_url);
  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("nats://") != std::string::npos);

  auto with_nats = cms::generate::ModelConfig{};
  with_nats.database_url = "postgres://x";
  with_nats.nats_url = "nats://nats:4222";
  const auto transport = cms::generate::make_generator_transport(with_nats);
  REQUIRE(transport.has_value());
  CHECK(*transport != nullptr);
}

TEST_CASE("the execution mode selects delegate by default and local only when named", "[generate]") {
  CHECK(cms::generate::parse_execution_mode("").value() == cms::generate::ExecutionMode::delegate);
  CHECK(cms::generate::parse_execution_mode("delegate").value() ==
        cms::generate::ExecutionMode::delegate);
  CHECK(cms::generate::parse_execution_mode("local").value() == cms::generate::ExecutionMode::local);
  const auto refused = cms::generate::parse_execution_mode("external");
  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("CMS_GENERATOR_EXECUTION_MODE") != std::string::npos);
  CHECK(refused.error().message.find("delegate") != std::string::npos);
  CHECK(refused.error().message.find("local") != std::string::npos);
  CHECK(cms::generate::execution_mode_name(cms::generate::ExecutionMode::delegate) == "delegate");
  CHECK(cms::generate::execution_mode_name(cms::generate::ExecutionMode::local) == "local");
}

namespace {

class CountingBackend final : public cms::generate::ProgramBackend {
 public:
  auto run_program(std::string_view, std::string_view, std::int64_t) -> cms::Result<std::string> override {
    ++calls;
    return std::string{"42\n"};
  }
  auto run_program_over(std::string_view, const std::vector<std::string>& inputs, std::int64_t)
      -> cms::Result<std::vector<cms::generate::ProgramRun>> override {
    ++calls;
    auto runs = std::vector<cms::generate::ProgramRun>{};
    for (const auto& input : inputs) {
      runs.push_back(cms::generate::ProgramRun{.is_ok = true, .output = input});
    }
    return runs;
  }
  auto measure_program(std::string_view, std::string_view, std::int64_t)
      -> cms::Result<cms::generate::ProgramMeasurement> override {
    ++calls;
    return cms::generate::ProgramMeasurement{.time_ms = 3, .peak_memory_kb = 4, .peak_reserved_kb = 5};
  }
  auto check_oracle(std::string_view, std::string_view input, std::int64_t)
      -> cms::Result<cms::generate::OracleCheck> override {
    ++calls;
    return cms::generate::OracleCheck{.smallest_input = std::string{input}, .answer = "ok\n"};
  }
  auto check_answer(std::string_view, std::string_view, std::string_view, std::int64_t)
      -> cms::Result<std::string> override {
    ++calls;
    return std::string{"ok"};
  }
  auto check_proof(std::string_view) -> cms::Result<void> override {
    ++calls;
    return {};
  }
  std::size_t calls{0};
};

}  // namespace

TEST_CASE("the delegate mode routes every program check through the judge backend", "[generate]") {
  auto backend = std::make_shared<CountingBackend>();
  cms::generate::install_program_backend(backend);
  const auto ran = cms::generate::run_program("int main(){}", "in", 1000);
  REQUIRE(ran.has_value());
  CHECK(*ran == "42\n");
  const auto oracle = cms::generate::check_oracle("src", "in", 1000);
  REQUIRE(oracle.has_value());
  CHECK(oracle->answer == "ok\n");
  const auto over = cms::generate::run_program_over("src", {"a", "b"}, 1000);
  REQUIRE(over.has_value());
  REQUIRE(over->size() == 2);
  CHECK(over->front().output == "a");
  const auto measured = cms::generate::measure_program("src", "in", 1000);
  REQUIRE(measured.has_value());
  CHECK(measured->time_ms == 3);
  CHECK(backend->calls == 4);
  cms::generate::install_program_backend(nullptr);
  CHECK(cms::generate::active_program_backend() == nullptr);
}

TEST_CASE("the generator bank assertion requests the ADR 0086 ceiling without content:publish",
          "[proto]") {
  const auto caps = cms::generate::bank_caller_caps();
  CHECK(caps == std::vector<std::string>{"content:read", "content:write", "generation:write"});
  CHECK(std::find(caps.begin(), caps.end(), "content:publish") == caps.end());
}
