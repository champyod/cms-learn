#include <cms/judge/archive.hpp>
#include <cms/judge/cgroup.hpp>
#include <cms/judge/heartbeat.hpp>
#include <cms/judge/job_plan.hpp>
#include <cms/judge/kafel.hpp>
#include <cms/judge/nsjail_sandbox.hpp>
#include <cms/judge/olympiad.hpp>
#include <cms/judge/polyglot.hpp>
#include <cms/judge/worker.hpp>
#include <cms/judge/wire_protocol.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sodium.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

auto deploy_dir() -> std::filesystem::path {
  return std::filesystem::path{CMS_NSJAIL_DEPLOY_DIR};
}

auto test_sandbox_uid() -> std::uint32_t {
  const auto uid = ::geteuid();
  return uid == 0 ? cms::judge::nsjail::DEFAULT_SANDBOX_OUTSIDE_UID
                  : static_cast<std::uint32_t>(uid);
}

auto test_sandbox_gid() -> std::uint32_t {
  const auto gid = ::getegid();
  return gid == 0 ? cms::judge::nsjail::DEFAULT_SANDBOX_OUTSIDE_GID
                  : static_cast<std::uint32_t>(gid);
}

struct TempDirectory {
  std::filesystem::path path;

  explicit TempDirectory(const std::string& name) {
    path = std::filesystem::temp_directory_path() /
           ("cms-judge-test-" + name + "-" + std::to_string(::getpid()));
    std::error_code error;
    std::filesystem::remove_all(path, error);
    std::filesystem::create_directories(path, error);
  }

  ~TempDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }

  TempDirectory(const TempDirectory&) = delete;
  auto operator=(const TempDirectory&) -> TempDirectory& = delete;
};

void append_u16(std::vector<std::byte>& out, std::uint32_t value) {
  out.push_back(static_cast<std::byte>(value & 0xFFU));
  out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
}

void append_u32(std::vector<std::byte>& out, std::uint32_t value) {
  append_u16(out, value & 0xFFFFU);
  append_u16(out, (value >> 16U) & 0xFFFFU);
}

void append_bytes(std::vector<std::byte>& out, std::string_view text) {
  for (const char ch : text) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
  }
}

void write_octal(std::vector<std::byte>& out, std::size_t offset, std::size_t width,
                 std::uint64_t value) {
  auto digits = std::string(width - 1, '0');
  for (std::size_t index = width - 1; index > 0; --index) {
    digits[index - 1] = static_cast<char>('0' + (value & 7U));
    value >>= 3U;
  }
  for (std::size_t index = 0; index < digits.size(); ++index) {
    out[offset + index] = static_cast<std::byte>(digits[index]);
  }
  out[offset + width - 1] = std::byte{0};
}

auto tar_entry(std::string_view name, std::string_view data, char type_flag,
               std::string_view prefix = {}) -> std::vector<std::byte> {
  auto out = std::vector<std::byte>{};
  auto header = std::vector<std::byte>(512, std::byte{0});
  for (std::size_t index = 0; index < name.size() && index < 100; ++index) {
    header[index] = static_cast<std::byte>(static_cast<unsigned char>(name[index]));
  }
  write_octal(header, 100, 8, 0644);
  write_octal(header, 108, 8, 0);
  write_octal(header, 116, 8, 0);
  write_octal(header, 124, 12, data.size());
  write_octal(header, 136, 12, 0);
  for (std::size_t index = 148; index < 156; ++index) {
    header[index] = static_cast<std::byte>(' ');
  }
  header[156] = static_cast<std::byte>(static_cast<unsigned char>(type_flag));
  const auto magic = std::string_view{"ustar"};
  for (std::size_t index = 0; index < magic.size(); ++index) {
    header[257 + index] = static_cast<std::byte>(static_cast<unsigned char>(magic[index]));
  }
  header[263] = static_cast<std::byte>('0');
  header[264] = static_cast<std::byte>('0');
  for (std::size_t index = 0; index < prefix.size() && index < 155; ++index) {
    header[345 + index] = static_cast<std::byte>(static_cast<unsigned char>(prefix[index]));
  }
  std::uint64_t sum = 0;
  for (const auto byte : header) {
    sum += static_cast<unsigned char>(std::to_integer<unsigned char>(byte));
  }
  write_octal(header, 148, 7, sum);
  header[155] = static_cast<std::byte>(' ');
  out.insert(out.end(), header.begin(), header.end());
  for (const char ch : data) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
  }
  while (out.size() % 512 != 0) {
    out.push_back(std::byte{0});
  }
  return out;
}

auto tar_archive(const std::vector<std::vector<std::byte>>& entries) -> std::vector<std::byte> {
  auto out = std::vector<std::byte>{};
  for (const auto& entry : entries) {
    out.insert(out.end(), entry.begin(), entry.end());
  }
  out.insert(out.end(), 1024, std::byte{0});
  return out;
}

struct ZipEntrySpec {
  std::string name;
  std::string data;
  std::uint32_t external_attributes{0x81A4U << 16U};
  std::uint16_t method{0};
};

auto zip_entry(std::string name, std::string data, std::uint16_t method = 0,
               std::uint32_t external_attributes = 0x81A4U << 16U) -> ZipEntrySpec {
  auto entry = ZipEntrySpec{};
  entry.name = std::move(name);
  entry.data = std::move(data);
  entry.external_attributes = external_attributes;
  entry.method = method;
  return entry;
}

auto zip_archive(const std::vector<ZipEntrySpec>& entries) -> std::vector<std::byte> {
  auto out = std::vector<std::byte>{};
  auto central = std::vector<std::byte>{};
  for (const auto& entry : entries) {
    const auto offset = static_cast<std::uint32_t>(out.size());
    append_u32(out, 0x04034b50U);
    append_u16(out, 20);
    append_u16(out, 0);
    append_u16(out, entry.method);
    append_u16(out, 0);
    append_u16(out, 0);
    append_u32(out, 0);
    append_u32(out, static_cast<std::uint32_t>(entry.data.size()));
    append_u32(out, static_cast<std::uint32_t>(entry.data.size()));
    append_u16(out, static_cast<std::uint32_t>(entry.name.size()));
    append_u16(out, 0);
    append_bytes(out, entry.name);
    append_bytes(out, entry.data);

    append_u32(central, 0x02014b50U);
    append_u16(central, 0x031EU);
    append_u16(central, 20);
    append_u16(central, 0);
    append_u16(central, entry.method);
    append_u16(central, 0);
    append_u16(central, 0);
    append_u32(central, 0);
    append_u32(central, static_cast<std::uint32_t>(entry.data.size()));
    append_u32(central, static_cast<std::uint32_t>(entry.data.size()));
    append_u16(central, static_cast<std::uint32_t>(entry.name.size()));
    append_u16(central, 0);
    append_u16(central, 0);
    append_u16(central, 0);
    append_u16(central, 0);
    append_u32(central, entry.external_attributes);
    append_u32(central, offset);
    append_bytes(central, entry.name);
  }
  const auto central_offset = static_cast<std::uint32_t>(out.size());
  out.insert(out.end(), central.begin(), central.end());
  append_u32(out, 0x06054b50U);
  append_u16(out, 0);
  append_u16(out, 0);
  append_u16(out, static_cast<std::uint32_t>(entries.size()));
  append_u16(out, static_cast<std::uint32_t>(entries.size()));
  append_u32(out, static_cast<std::uint32_t>(central.size()));
  append_u32(out, central_offset);
  append_u16(out, 0);
  return out;
}

void test_wire_protocol() {
  using namespace cms::judge::wire;
  auto job = JudgeJob{};
  job.job_id = "01950000-0000-7000-8000-000000000001";
  job.job_kind = JudgeJobKind::submission;
  job.submission_id = "01950000-0000-7000-8000-000000000002";
  job.run_id = "01950000-0000-7000-8000-000000000003";
  job.task_ref = TaskVersionRef{.task_id = "sum-array", .task_version = 3};
  job.task_kind = TaskKind::interactive;
  job.checker_kind = CheckerKind::interactive;
  job.language = LanguageId::cpp20;
  job.source_ref = ObjectRef{.bucket = "submissions", .key = "k", .sha256_hex = std::string(64, 'a'),
                             .size_bytes = 1234};
  job.time_limit_ms = 2000;
  job.memory_used_limit_mb = 256;
  job.memory_reserved_limit_mb = 512;
  job.compile_time_limit_ms = 10000;
  job.compile_memory_limit_mb = 1024;
  job.output_limit_bytes = 65536;
  job.max_binary_bytes = 1048576;
  job.fail_fast_subtask = false;
  job.scoring_mode = ScoringMode::binary;
  job.request_id = "req-1";
  job.traceparent = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
  job.enqueued_at_epoch_ms = 1700000000123;
  const auto encoded_job = encode_judge_job(job);
  const auto decoded_job = decode_judge_job(encoded_job);
  expect(decoded_job.has_value(), "JudgeJob proto roundtrip");
  if (decoded_job.has_value()) {
    expect(decoded_job->job_id == job.job_id && decoded_job->language == LanguageId::cpp20 &&
               decoded_job->task_kind == TaskKind::interactive &&
               decoded_job->checker_kind == CheckerKind::interactive &&
               decoded_job->task_ref.task_version == 3 &&
               decoded_job->source_ref.size_bytes == 1234 &&
               decoded_job->scoring_mode == ScoringMode::binary &&
               !decoded_job->fail_fast_subtask &&
               decoded_job->enqueued_at_epoch_ms == 1700000000123,
           "JudgeJob fields survive encoding");
  }

  auto event = JudgeEvent{};
  event.job_id = job.job_id;
  event.job_kind = JudgeJobKind::submission;
  event.submission_id = job.submission_id;
  event.run_id = job.run_id;
  event.event_seq = 7;
  event.event_kind = JudgeEventKind::test_finished;
  event.subtask_position = 2;
  event.test_ordinal = 5;
  event.verdict = Verdict::wrong_answer;
  event.time_ms = 123;
  event.memory_kb = 4567;
  event.score_fraction = 0.5;
  event.total_score = 12.5;
  event.max_score = 100.0;
  event.short_circuited = true;
  event.message = std::string(5000, 'x');
  event.compiler_output = std::string(70 * 1024, 'y');
  event.sandbox_profile_version = "v1";
  event.cgroup_events_summary = "max=0 oom=0 oom_kill=0";
  event.request_id = "req-1";
  event.traceparent = "trace";
  event.occurred_at_epoch_ms = 1700000001000;
  const auto encoded_event = encode_judge_event(event);
  const auto decoded_event = decode_judge_event(encoded_event);
  expect(decoded_event.has_value(), "JudgeEvent proto roundtrip");
  if (decoded_event.has_value()) {
    expect(decoded_event->job_id == job.job_id && decoded_event->event_seq == 7 &&
               decoded_event->verdict == Verdict::wrong_answer &&
               decoded_event->score_fraction == 0.5 && decoded_event->short_circuited &&
               decoded_event->cgroup_events_summary == "max=0 oom=0 oom_kill=0" &&
               decoded_event->occurred_at_epoch_ms == 1700000001000,
           "JudgeEvent fields survive encoding");
    expect(decoded_event->message.size() == MAX_EVENT_MESSAGE_BYTES,
           "message capped at 4 KiB");
    expect(decoded_event->compiler_output.size() == MAX_COMPILER_OUTPUT_BYTES,
           "compiler_output capped at 64 KiB");
  }
  auto multibyte = std::string{};
  for (int index = 0; index < 2000; ++index) {
    multibyte += "\xE0\xB8\x81";
  }
  const auto truncated = truncate_utf8(multibyte, 10);
  expect(truncated.size() == 9, "UTF-8 truncation never splits a code point");
  expect(truncate_utf8("a\xFFz", 10) == "a", "invalid UTF-8 terminates the prefix");

  expect(build_judge_job_subject(JudgeJobKind::submission).value() == "cms.judge.jobs.submission",
         "job subject for submission");
  expect(build_judge_event_subject(JudgeJobKind::submission, job.job_id).value() ==
             "cms.judge.events.submission." + job.job_id,
         "event subject shape");
  const auto parsed = parse_judge_event_subject("cms.judge.events.certify.job-1");
  expect(parsed.has_value() && parsed->job_kind == JudgeJobKind::certification &&
             parsed->job_id == "job-1",
         "event subject parses kind and job id");
  expect(!parse_judge_event_subject("cms.judge.events.submission.job.1").has_value(),
         "event subject rejects a dot inside job id");
  expect(!parse_judge_event_subject("cms.judge.events.submission.").has_value(),
         "event subject rejects an empty job id");
  expect(!build_judge_event_subject(JudgeJobKind::submission, "bad*id").has_value(),
         "wildcard job id rejected");
  const auto short_event = std::span<const std::byte>{encoded_event.data(), 3};
  expect(!decode_judge_event(short_event).has_value(), "truncated protobuf rejected");
  const auto object_ref = ObjectRef{.bucket = "tasks", .key = "bundle.tar",
                                    .sha256_hex = std::string(64, 'b'), .size_bytes = 4321};
  const auto decoded_ref = decode_object_ref(encode_object_ref(object_ref));
  expect(decoded_ref.has_value() && decoded_ref->bucket == "tasks" &&
             decoded_ref->key == "bundle.tar" && decoded_ref->sha256_hex == object_ref.sha256_hex &&
             decoded_ref->size_bytes == 4321,
         "ObjectRef proto roundtrip");
  const auto overflow = std::array<std::byte, 12>{std::byte{0x08}, std::byte{0xFF}, std::byte{0xFF},
                                                  std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF},
                                                  std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF},
                                                  std::byte{0xFF}, std::byte{0x01}, std::byte{0}};
  expect(!detail::decode_timestamp(std::span<const std::byte>{overflow.data(), 11}).has_value(),
         "timestamp varint overflow rejected without signed UB");
}

void test_kafel_and_manifest() {
  using namespace cms::judge::nsjail;
  const auto dir = deploy_dir();
  const auto manifest = load_polyglot_manifest(dir / "languages.json");
  expect(manifest.has_value(), "languages.json loads");
  if (!manifest.has_value()) {
    return;
  }
  expect(manifest->languages.size() == POLYGLOT_PROFILE_COUNT, "ten polyglot profiles declared");
  expect(manifest->schema_version == POLYGLOT_MANIFEST_SCHEMA, "manifest schema version");
  expect(manifest->sandbox_profile_version == "nsjail-kafel-cgroupsv2-v1",
         "sandbox profile version");
  expect(validate_manifest_bundle(*manifest, dir).has_value(),
         "every manifest Kafel policy loads and forbids network");
  for (const auto language : {cms::judge::wire::LanguageId::c17, cms::judge::wire::LanguageId::cpp11,
                              cms::judge::wire::LanguageId::cpp14, cms::judge::wire::LanguageId::cpp17,
                              cms::judge::wire::LanguageId::cpp20, cms::judge::wire::LanguageId::cpp23,
                              cms::judge::wire::LanguageId::python3_cpython,
                              cms::judge::wire::LanguageId::python3_pypy,
                              cms::judge::wire::LanguageId::java_lts,
                              cms::judge::wire::LanguageId::rust}) {
    auto profile = find_profile(*manifest, language);
    expect(profile.has_value(), "profile exists for " +
                                    std::string{cms::judge::wire::language_token(language)});
  }
  const auto cpp20 = find_profile(*manifest, cms::judge::wire::LanguageId::cpp20);
  expect(cpp20.has_value() && cpp20.value()->compile_argv.size() > 2 &&
             cpp20.value()->compile_argv[1] == "-std=gnu++20",
         "C++20 profile uses gnu++20");
  const auto c17 = find_profile(*manifest, cms::judge::wire::LanguageId::c17);
  expect(c17.has_value() && c17.value()->compile_argv[0] == "gcc" &&
             c17.value()->compile_argv[1] == "-std=gnu17",
         "C17 profile uses TOI gnu17");
  const auto python = find_profile(*manifest, cms::judge::wire::LanguageId::python3_cpython);
  expect(python.has_value() && python.value()->run_argv[0] == "python3", "CPython run profile");
  const auto pypy = find_profile(*manifest, cms::judge::wire::LanguageId::python3_pypy);
  expect(pypy.has_value() && pypy.value()->run_argv[0] == "pypy3", "PyPy3 run profile");
  const auto java = find_profile(*manifest, cms::judge::wire::LanguageId::java_lts);
  expect(java.has_value() && java.value()->run_argv[0] == "java" &&
             std::find(java.value()->run_argv.begin(), java.value()->run_argv.end(),
                       "-XX:-UseContainerSupport") != java.value()->run_argv.end(),
         "Java LTS run profile suppresses the cgroup container warning");
  const auto rust = find_profile(*manifest, cms::judge::wire::LanguageId::rust);
  expect(rust.has_value() && rust.value()->compile_argv[0] == "rustc", "Rust compile profile");

  const auto expanded = expand_argv({"{source}", "{output}", "{binary}"},
                                    {{"source", "/work/solution.cpp"}, {"output", "/work/solution"},
                                     {"binary", "/work/solution"}});
  expect(expanded.has_value() && expanded->size() == 3 && (*expanded)[1] == "/work/solution",
         "argv placeholders expand");
  expect(!expand_argv({"{unknown}"}, {}).has_value(), "unknown placeholder rejected");

  const auto cpp_run = load_kafel_policy(dir / "kafel", "cpp.run.kafel");
  expect(cpp_run.has_value() && kafel_permits(cpp_run->text, "read") &&
             !kafel_permits(cpp_run->text, "socket") && kafel_forbids_network(cpp_run->text),
         "C++ run policy allows read and forbids network");
  const auto python_run = load_kafel_policy(dir / "kafel", "python3.run.kafel");
  expect(python_run.has_value() && kafel_permits(python_run->text, "clone") &&
             !kafel_permits(cpp_run->text, "clone"),
         "per-language allowlists differ (Python may clone threads, C++ run may not)");
  const auto checker = load_kafel_policy(dir / "kafel", "checker.kafel");
  expect(checker.has_value() && kafel_permits(checker->text, "openat") &&
             !kafel_permits(checker->text, "fork") && kafel_forbids_network(checker->text),
         "checker policy allows file I/O and forbids fork/network");
  const auto interactor = load_kafel_policy(dir / "kafel", "interactor.kafel");
  expect(interactor.has_value() && kafel_permits(interactor->text, "poll") &&
             kafel_permits(interactor->text, "read") && kafel_permits(interactor->text, "write") &&
             !kafel_permits(interactor->text, "clone") && kafel_forbids_network(interactor->text),
         "interactor policy covers two-pipe polling and forbids clone/network");

  expect(validate_kafel_policy("POLICY p { ALLOW { read } } USE p DEFAULT KILL").has_value(),
         "default-deny policy with a KILL default accepted");
  expect(validate_kafel_policy("#define clone3 435\nPOLICY p { ALLOW { clone3, read } } USE p DEFAULT KILL_PROCESS")
             .has_value(),
         "a #define for a syscall the bundled Kafel table predates is accepted");
  const auto denied = std::string_view{"POLICY p { ERRNO(1) { socket, connect }, ALLOW { read } } USE p DEFAULT KILL"};
  expect(validate_kafel_policy(denied).has_value() && kafel_permits(denied, "read") &&
             !kafel_permits(denied, "socket") && kafel_forbids_network(denied),
         "a deny block keeps socket out of the allowlist");
  expect(!kafel_forbids_network("POLICY p { ALLOW { socket, read } } USE p DEFAULT KILL"),
         "socket in allowlist is detected");
  expect(!validate_kafel_policy("").has_value(), "empty policy rejected");
  expect(!validate_kafel_policy("POLICY p { ALLOW { } } USE p DEFAULT KILL").has_value(),
         "empty ALLOW block rejected");
  expect(!validate_kafel_policy("POLICY p { ALLOW { read } } USE q DEFAULT KILL").has_value(),
         "USE must match declared policy");
  expect(!validate_kafel_policy("POLICY p { ALLOW { read } } USE p DEFAULT").has_value(),
         "DEFAULT without an action rejected");
  expect(!validate_kafel_policy("POLICY p { ALLOW { read } } USE p DEFAULT ALLOW").has_value(),
         "DEFAULT ALLOW rejected");
  expect(!validate_kafel_policy("POLICY p { ALLOW { read } } USE p DEFAULT KILL extra").has_value(),
         "trailing tokens after the DEFAULT action rejected");
  expect(validate_kafel_policy("POLICY p { ALLOW { read } } USE p DEFAULT KILL\n").has_value(),
         "a trailing newline is accepted");
  expect(!parse_polyglot_manifest("{\"schema_version\": 2}").has_value(),
         "manifest rejects wrong schema version");
  expect(!parse_polyglot_manifest("{duplicate: 1}").has_value(),
         "manifest rejects malformed JSON");
}

void test_nsjail_sandbox() {
  using namespace cms::judge::nsjail;
  const auto dir = deploy_dir();
  auto policy = load_kafel_policy(dir / "kafel", "cpp.run.kafel");
  expect(policy.has_value(), "load cpp run policy for sandbox test");
  if (!policy.has_value()) {
    return;
  }
  auto spec = SandboxSpec{};
  spec.role = SandboxRole::run;
  spec.job_id = "job-42";
  spec.sandbox_profile_version = "nsjail-kafel-cgroupsv2-v1";
  spec.scratch_dir = "/var/lib/cms/judge/scratch/job-42";
  spec.executable = "/work/solution";
  spec.arguments = {"--flag"};
  spec.limits = ResourceLimits{.address_space_bytes = 512LL * BYTES_PER_MIB,
                               .processes = 32,
                               .file_size_bytes = 64LL * 1024 * 1024,
                               .open_files = 64,
                               .cpu_time_seconds = 3};
  spec.time_limit_ms = 2000;
  spec.memory_limit_bytes = 512LL * BYTES_PER_MIB;
  spec.output_limit_bytes = 64LL * 1024 * 1024;
  spec.max_binary_bytes = 32LL * 1024 * 1024;
  spec.kafel_policy = policy->text;
  const auto config = render_nsjail_config(spec);
  expect(config.has_value(), "nsjail config renders");
  if (config.has_value()) {
    expect(config->find("clone_newnet: true") != std::string::npos,
           "clone_newnet is set in every config");
    expect(config->find("src: \"/\" dst: \"/\" is_bind: true rw: false") != std::string::npos,
           "rootfs bind is read-only");
    expect(config->find("dst: \"/work\" is_bind: true rw: true") != std::string::npos,
           "scratch mount is the only writable mount");
    expect(config->find("rlimit_as: 512\n") != std::string::npos &&
               config->find("rlimit_nproc: 32\n") != std::string::npos &&
               config->find("rlimit_nproc_type: VALUE\n") != std::string::npos &&
               config->find("rlimit_fsize: 64\n") != std::string::npos &&
               config->find("rlimit_nofile: 64\n") != std::string::npos,
           "RLIMIT_AS/NPROC/FSIZE/NOFILE are rendered in nsjail's units and rlimit_nproc is enforced");
    expect(config->find("use_cgroupv2: true") != std::string::npos &&
               config->find("cgroup_mem_max: ") != std::string::npos &&
               config->find("cgroup_pids_max: ") != std::string::npos,
           "cgroups v2 accounting is requested");
    expect(config->find("seccomp_string: \"") != std::string::npos,
           "Kafel seccomp policy is embedded");
    expect(config->find("time_limit: 2") != std::string::npos, "wall clock limit rendered");
    expect(config->find("keep_env: false") != std::string::npos, "environment is not inherited");
    expect(config->find("envar: \"PATH=/usr/local/bin:/usr/bin:/bin\"") != std::string::npos &&
               config->find("envar: \"TMPDIR=/work\"") != std::string::npos &&
               config->find("envar: \"HOME=/work\"") != std::string::npos,
           "toolchains get PATH, TMPDIR and HOME while no other environment is inherited");
    expect(config->find("clone_newuser: true") != std::string::npos &&
               config->find("uidmap { inside_id: \"99999\" outside_id: \"65534\" count: 1 }") !=
                   std::string::npos &&
               config->find("gidmap { inside_id: \"99999\" outside_id: \"65534\" count: 1 }") !=
                   std::string::npos &&
               config->find("outside_id: \"\"") == std::string::npos,
           "user namespace maps an explicit non-zero outside uid/gid");
    expect(config->find("cgroup_mount") == std::string::npos,
           "no unverified cgroup_mount field is rendered");
  }
  auto cgroup_spec = spec;
  cgroup_spec.cgroupv2_mount = "/sys/fs/cgroup/cms-judge";
  cgroup_spec.cgroup_mem_parent = "job-42-run";
  const auto cgroup_cfg = render_nsjail_config(cgroup_spec);
  expect(cgroup_cfg.has_value() &&
             cgroup_cfg->find("cgroupv2_mount: \"/sys/fs/cgroup/cms-judge\"") != std::string::npos &&
             cgroup_cfg->find("cgroup_mem_parent: \"job-42-run\"") != std::string::npos,
         "delegated cgroupv2_mount and cgroup_mem_parent are rendered when set");
  auto no_nsjail_cg = spec;
  no_nsjail_cg.use_cgroupv2 = false;
  const auto no_cg_cfg = render_nsjail_config(no_nsjail_cg);
  expect(no_cg_cfg.has_value() && no_cg_cfg->find("use_cgroupv2: true") == std::string::npos,
         "use_cgroupv2 omitted when parent manages the delegated cgroup directly");
  auto bad_uid = spec;
  bad_uid.outside_uid = 0;
  expect(!render_nsjail_config(bad_uid).has_value(), "outside_uid=0 is rejected");
  auto bad_gid = spec;
  bad_gid.outside_gid = 0;
  expect(!render_nsjail_config(bad_gid).has_value(), "outside_gid=0 is rejected");
  auto bad_cg_parent = spec;
  bad_cg_parent.cgroup_mem_parent = "../escape";
  expect(!render_nsjail_config(bad_cg_parent).has_value(),
         "cgroup_mem_parent traversal is rejected");
  const auto argv = build_nsjail_argv("/run/config.pb", spec);
  expect(argv.has_value() && argv->size() == 6 && (*argv)[0] == "nsjail" &&
             (*argv)[1] == "--config" && (*argv)[2] == "/run/config.pb" && (*argv)[3] == "--" &&
             (*argv)[4] == "/work/solution" && (*argv)[5] == "--flag",
         "nsjail argv invokes nsjail --config ... -- executable args");

  auto bad = spec;
  bad.network_isolated = false;
  expect(!render_nsjail_config(bad).has_value(), "network_isolated=false rejected");
  bad = spec;
  bad.kafel_policy = "POLICY p { ALLOW { read, socket, connect } } USE p DEFAULT KILL";
  expect(!render_nsjail_config(bad).has_value(), "Kafel policy with network syscall rejected");
  bad = spec;
  bad.extra_mounts.push_back(MountSpec{.source = "/data", .target = "/data", .read_only = false});
  expect(!render_nsjail_config(bad).has_value(), "writable extra mount rejected");
  bad = spec;
  bad.limits.processes = 0;
  expect(!render_nsjail_config(bad).has_value(), "zero rlimit rejected");
  bad = spec;
  bad.stdin_file = "relative/input";
  expect(!render_nsjail_config(bad).has_value(), "relative stdin file rejected");
  bad = std::move(spec);
  bad.scratch_dir = "relative/path";
  expect(!render_nsjail_config(bad).has_value(), "relative scratch path rejected");

  const auto limits = build_resource_limits(SandboxRole::compile,
                                            JobSandboxInputs{.time_limit_ms = 2000,
                                                             .memory_used_limit_mb = 256,
                                                             .memory_reserved_limit_mb = 512,
                                                             .compile_time_limit_ms = 10000,
                                                             .compile_memory_limit_mb = 1024,
                                                             .output_limit_bytes = 65536,
                                                             .max_binary_bytes = 4096,
                                                             .rlimit_nproc = 64,
                                                             .rlimit_nofile = 64});
  expect(limits.address_space_bytes == 1024LL * BYTES_PER_MIB &&
             limits.file_size_bytes == 4096 && limits.cpu_time_seconds == 11,
         "compile limits derive from compile_* and max_binary_bytes");
}

void test_archive() {
  using namespace cms::judge::nsjail;
  const auto valid = tar_archive({tar_entry("dir/", "", '5'), tar_entry("dir/a.txt", "hello", '0')});
  auto parsed = parse_archive(valid, 1024);
  expect(parsed.has_value() && parsed->format == "tar" && parsed->entries.size() == 2 &&
             parsed->total_bytes == 5,
         "valid tar with directory and file parses");
  if (parsed.has_value()) {
    expect(parsed->entries[1].path == "dir/a.txt" &&
               std::string(reinterpret_cast<const char*>(parsed->entries[1].data.data()),
                           parsed->entries[1].data.size()) == "hello",
           "tar member content preserved");
    TempDirectory scratch("extract");
    const auto destination = scratch.path / "result";
    auto extracted = extract_archive(*parsed, destination);
    expect(extracted.has_value(), "valid archive extracts");
    expect(std::filesystem::exists(destination / "dir" / "a.txt"),
           "extracted file exists under destination");
    const auto file_mode = std::filesystem::status(destination / "dir" / "a.txt").permissions();
    expect((file_mode & std::filesystem::perms::owner_read) != std::filesystem::perms::none &&
               (file_mode & std::filesystem::perms::group_read) != std::filesystem::perms::none &&
               (file_mode & std::filesystem::perms::others_read) == std::filesystem::perms::none,
           "extracted file mode is explicit 0640");
    expect(!std::filesystem::exists(scratch.path / "result.tmp"),
           "no temporary extraction directory remains");
    expect(std::filesystem::exists(destination) && !extract_archive(*parsed, destination).has_value(),
           "existing destination is refused rather than overwritten");
    const auto conflict = ParsedArchive{.format = "tar",
                                        .entries = {ArchiveEntry{.path = "a",
                                                                 .type = ArchiveEntryType::file,
                                                                 .data = {}},
                                                    ArchiveEntry{.path = "a/b",
                                                                 .type = ArchiveEntryType::file,
                                                                 .data = {}}},
                                        .total_bytes = 0};
    expect(!extract_archive(conflict, scratch.path / "conflict").has_value(),
           "conflicting member paths fail extraction");
    expect(!std::filesystem::exists(scratch.path / "conflict"),
           "failed extraction leaves no destination or temp directory");
  }
  const auto traversal = tar_archive({tar_entry("../evil.txt", "x", '0')});
  expect(!parse_archive(traversal, 1024).has_value(), "tar traversal member rejected");
  const auto absolute = tar_archive({tar_entry("/etc/passwd", "x", '0')});
  expect(!parse_archive(absolute, 1024).has_value(), "tar absolute member rejected");
  const auto symlink = tar_archive({tar_entry("link", "", '2')});
  expect(!parse_archive(symlink, 1024).has_value(), "tar symlink entry rejected");
  const auto hardlink = tar_archive({tar_entry("link", "", '1')});
  expect(!parse_archive(hardlink, 1024).has_value(), "tar hardlink entry rejected");
  const auto bomb = tar_archive({tar_entry("a.txt", std::string(100, 'a'), '0')});
  expect(!parse_archive(bomb, 10).has_value(), "tar exceeding declared bundle size rejected");
  const auto duplicate = tar_archive({tar_entry("a.txt", "a", '0'), tar_entry("a.txt", "b", '0')});
  expect(!parse_archive(duplicate, 1024).has_value(), "duplicate tar member rejected");
  const auto backslash = tar_archive({tar_entry("dir\\evil", "x", '0')});
  expect(!parse_archive(backslash, 1024).has_value(), "tar backslash path rejected");
  auto truncated = valid;
  truncated.resize(truncated.size() - 1600);
  expect(!parse_archive(truncated, 1024).has_value() ||
             parse_archive(truncated, 1024)->entries.size() < 2,
         "truncated tar rejected or incomplete");
  expect(!is_safe_archive_path("../a"), "is_safe_archive_path rejects dot-dot");
  expect(!is_safe_archive_path("/abs"), "is_safe_archive_path rejects absolute");
  expect(is_safe_archive_path("a/b/c.txt") && !is_safe_archive_path("a//b") &&
             !is_safe_archive_path("a/./b"),
         "is_safe_archive_path accepts nested relative names only");

  const auto zip = zip_archive({zip_entry("sub/file.txt", "zipdata")});
  const auto parsed_zip = parse_archive(zip, 1024);
  expect(parsed_zip.has_value() && parsed_zip->format == "zip" &&
             parsed_zip->entries.size() == 1 && parsed_zip->entries[0].path == "sub/file.txt" &&
             parsed_zip->entries[0].data.size() == 7,
         "stored zip parses");
  const auto zip_traversal = zip_archive({zip_entry("../evil", "x")});
  expect(!parse_archive(zip_traversal, 1024).has_value(), "zip-slip member rejected");
  const auto zip_symlink = zip_archive({zip_entry("link", "/etc/passwd", 0, 0xA1FFU << 16U)});
  expect(!parse_archive(zip_symlink, 1024).has_value(), "zip symlink entry rejected");
  const auto zip_deflate = zip_archive({zip_entry("a.txt", "x", 8)});
  expect(!parse_archive(zip_deflate, 1024).has_value(), "compressed zip entry rejected");
  const auto zip_bomb = zip_archive({zip_entry("a.txt", std::string(100, 'z'))});
  expect(!parse_archive(zip_bomb, 10).has_value(), "zip exceeding declared size rejected");
  expect(!parse_archive(valid, 0).has_value(), "zero declared bundle size rejected");
  expect(!parse_archive(valid, static_cast<std::size_t>(MAX_ARCHIVE_BUNDLE_BYTES) + 1).has_value(),
         "oversize declared bundle rejected");
}

void test_cgroup() {
  using namespace cms::judge::nsjail;
  const auto cpu = parse_cpu_stat("usage_usec 12345\nuser_usec 100\nsystem_usec 200\n"
                                  "nr_periods 5\nnr_throttled 1\nthrottled_usec 42\n");
  expect(cpu.has_value() && cpu->usage_usec == 12345 && cpu->user_usec == 100 &&
             cpu->system_usec == 200 && cpu->nr_periods == 5 && cpu->nr_throttled == 1 &&
             cpu->throttled_usec == 42,
         "cpu.stat parsed");
  expect(!parse_cpu_stat("user_usec 1\n").has_value(), "cpu.stat without usage_usec rejected");
  expect(!parse_cpu_stat("usage_usec abc\n").has_value(), "non-numeric cpu.stat rejected");
  const auto peak = parse_memory_peak("7340032\n");
  expect(peak.has_value() && *peak == 7340032, "memory.peak parsed");
  const auto events = parse_memory_events("low 0\nhigh 0\nmax 3\noom 1\noom_kill 1\noom_group_kill 0\n");
  expect(events.has_value() && events->counts.at("max") == 3 && events->counts.at("oom_kill") == 1,
         "memory.events parsed");
  expect(!parse_memory_events("low 0\n").has_value(), "memory.events missing max/oom_kill rejected");
  if (events.has_value()) {
    expect(summarize_memory_events(*events) ==
               "low=0 high=0 max=3 oom=1 oom_kill=1 oom_group_kill=0",
           "cgroup event summary is canonical");
  }
  TempDirectory root("cgroup");
  auto cgroup = CgroupV2::create(root.path, "job-7", 512ULL * 1024 * 1024, 100, 64);
  expect(cgroup.has_value(), "cgroup directory created under the delegated root");
  if (!cgroup.has_value()) {
    return;
  }
  expect(std::filesystem::exists(root.path / "job-7" / "memory.max") &&
             std::filesystem::exists(root.path / "job-7" / "cpu.max") &&
             std::filesystem::exists(root.path / "job-7" / "pids.max"),
         "memory, cpu, and pids limits written");
  expect(cgroup->attach_process(12345).has_value(), "attach_process writes cgroup.procs");
  {
    auto procs = std::ifstream{cgroup->path() / "cgroup.procs"};
    auto pid_text = std::string{};
    std::getline(procs, pid_text);
    expect(pid_text == "12345", "cgroup.procs records the attached process id");
  }
  expect(!cgroup->attach_process(0).has_value() && !cgroup->attach_process(-7).has_value(),
         "attach_process rejects non-positive pids");
  {
    std::ofstream{cgroup->path() / "cpu.stat"}
        << "usage_usec 500\nuser_usec 400\nsystem_usec 100\nthrottled_usec 0\n"
           "nr_periods 1\nnr_throttled 0\n";
    std::ofstream{cgroup->path() / "memory.peak"} << "4096\n";
    std::ofstream{cgroup->path() / "memory.events"}
        << "low 0\nhigh 0\nmax 0\noom 0\noom_kill 0\noom_group_kill 0\n";
  }
  const auto accounting = cgroup->read_accounting();
  expect(accounting.has_value() && accounting->cpu.usage_usec == 500 &&
             accounting->memory_peak_bytes == 4096 &&
             accounting->memory_events.counts.at("oom_kill") == 0,
         "cgroup accounting reads cpu.stat, memory.peak, memory.events");
  expect(cgroup->remove().has_value() && !std::filesystem::exists(root.path / "job-7"),
         "cgroup directory removed");
  std::filesystem::create_directories(root.path / "stale-job");
  auto stale = CgroupV2::create(root.path, "stale-job", 1024, 100, 64);
  expect(stale.has_value(), "stale cgroup directory is removed before create");
  expect(!CgroupV2::create(root.path, "bad/id", 1024, 100, 64).has_value(),
         "job id with slash rejected as cgroup name");
  expect(!CgroupV2::create(root.path, "job-8", 1024, 0, 64).has_value(),
         "zero cpu quota rejected");
  expect(CgroupV2::create(std::filesystem::path{"/nonexistent-cgroup-root"}, "job-9", 1024, 100, 64)
             .error()
             .code == cms::ErrorCode::unavailable,
         "missing cgroup root reported unavailable");
}

void test_olympiad_and_heartbeat() {
  using namespace cms::judge::nsjail;
  using namespace cms::judge::wire;
  const auto batch = plan_task_execution(TaskKind::batch, CheckerKind::testlib);
  expect(batch.has_value() && batch->needs_student_compile && batch->needs_student_run &&
             batch->needs_checker && !batch->needs_interactor && batch->stdin_source == "input_file",
         "batch plan compiles, runs with input file, and checks");
  const auto interactive = plan_task_execution(TaskKind::interactive, CheckerKind::interactive);
  expect(interactive.has_value() && interactive->needs_interactor &&
             interactive->stdin_source == "interactor_pipe" &&
             interactive->stdout_sink == "interactor_pipe" &&
             interactive->interactor_argv_template ==
                 std::vector<std::string>{"{interactor}", "{input}", "{answer}"},
         "interactive plan wires the two pipes and interactor args");
  const auto grader = plan_task_execution(TaskKind::grader_linked, CheckerKind::testlib);
  expect(grader.has_value() && grader->links_grader && grader->needs_student_compile &&
             grader->needs_student_run,
         "grader-linked plan links the grader");
  const auto output_only = plan_task_execution(TaskKind::output_only, CheckerKind::token);
  expect(output_only.has_value() && !output_only->needs_student_compile &&
             !output_only->needs_student_run && output_only->needs_checker &&
             output_only->stdin_source == "none",
         "output-only plan skips compile and run");
  expect(!plan_task_execution(TaskKind::batch, CheckerKind::interactive).has_value(),
         "batch with interactive checker rejected");
  expect(!plan_task_execution(TaskKind::interactive, CheckerKind::testlib).has_value(),
         "interactive task with testlib checker kind rejected");
  expect(!plan_task_execution(TaskKind::unspecified, CheckerKind::testlib).has_value(),
         "unspecified task kind rejected");
  expect(map_checker_exit_code(0) == Verdict::ok && map_checker_exit_code(1) == Verdict::wrong_answer &&
             map_checker_exit_code(2) == Verdict::wrong_format &&
             map_checker_exit_code(3) == Verdict::check_failed &&
             map_checker_exit_code(4) == Verdict::wrong_format &&
             map_checker_exit_code(5) == Verdict::partially_correct &&
             map_checker_exit_code(17) == Verdict::partially_correct &&
             map_checker_exit_code(-9) == Verdict::system_failed &&
             map_checker_exit_code(99) == Verdict::check_failed,
         "testlib checker exit codes map to verdicts");
  expect(map_interactor_exit_code(0) == InteractorOutcome::finished &&
             map_interactor_exit_code(1) == InteractorOutcome::contestant_lost &&
             map_interactor_exit_code(2) == InteractorOutcome::interactor_failed,
         "interactor exit codes map to outcomes");
  const auto pipes = interactive_pipe_contract();
  expect(pipes.student_stdin_from_interactor_stdout &&
             pipes.interactor_stdin_from_student_stdout && pipes.interactor_log_is_checker_output,
         "interactive pipe contract is fixed");

  const auto plan = make_heartbeat_plan(180'000'000'000LL);
  expect(plan.has_value() && plan->interval_ns == 60'000'000'000LL,
         "heartbeat interval is ack_wait / 3");
  expect(!make_heartbeat_plan(2).has_value(), "ack_wait below 3ns rejected");
  auto now = std::chrono::steady_clock::time_point{};
  auto extensions = 0;
  auto heartbeat = InProgressHeartbeat{
      *plan, [&extensions]() -> cms::Result<void> {
        ++extensions;
        return {};
      },
      [&now]() { return now; }};
  now += std::chrono::seconds{59};
  auto tick = heartbeat.tick();
  expect(tick.has_value() && !*tick && extensions == 0, "heartbeat does not fire before ack_wait/3");
  now += std::chrono::seconds{1};
  tick = heartbeat.tick();
  expect(tick.has_value() && *tick && extensions == 1 && heartbeat.extensions() == 1,
         "heartbeat fires at ack_wait/3");
  auto failing = InProgressHeartbeat{
      *plan, []() -> cms::Result<void> {
        return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable, "nats down"));
      },
      [&now]() { return now; }};
  now += std::chrono::seconds{61};
  auto failed = failing.tick();
  expect(!failed.has_value() && failed.error().code == cms::ErrorCode::unavailable,
         "failed ack extension reports unavailable");
}

void test_job_plan() {
  using namespace cms::judge::nsjail;
  using namespace cms::judge::wire;
  const auto manifest = load_polyglot_manifest(deploy_dir() / "languages.json");
  expect(manifest.has_value(), "manifest loads for job plan");
  if (!manifest.has_value()) {
    return;
  }
  auto job = JudgeJob{};
  job.job_id = "job-900";
  job.job_kind = JudgeJobKind::submission;
  job.submission_id = "01950000-0000-7000-8000-000000000002";
  job.run_id = "01950000-0000-7000-8000-000000000003";
  job.task_ref = TaskVersionRef{.task_id = "sum-array", .task_version = 1};
  job.task_kind = TaskKind::batch;
  job.checker_kind = CheckerKind::testlib;
  job.language = LanguageId::cpp17;
  job.time_limit_ms = 2000;
  job.memory_used_limit_mb = 256;
  job.memory_reserved_limit_mb = 512;
  job.compile_time_limit_ms = 5000;
  job.compile_memory_limit_mb = 1024;
  job.output_limit_bytes = 65536;
  job.max_binary_bytes = 1048576;
  const auto request = JobPlanRequest{
      .scratch_dir = "/var/lib/cms/judge/scratch/job-900",
      .tools_dir = "/opt/cms/judge/tools",
      .input_file = "/var/lib/cms/judge/data/input",
      .answer_file = "/var/lib/cms/judge/data/answer",
      .submitted_output = "/var/lib/cms/judge/data/output",
  };
  const auto plan = plan_job(job, *manifest, deploy_dir(), request);
  expect(plan.has_value(), "batch C++17 job plans");
  if (!plan.has_value()) {
    return;
  }
  expect(plan->compile.has_value() && plan->run.has_value() && plan->checker.has_value() &&
             !plan->interactor.has_value(),
         "batch plan builds compile, run, and separate checker sandboxes");
  if (plan->compile.has_value()) {
    const auto config = render_nsjail_config(*plan->compile);
    expect(config.has_value() && config->find("clone_newnet: true") != std::string::npos &&
               config->find("cgroup_mem_max: 1073741824") != std::string::npos,
           "compile sandbox is network-isolated with compile memory limit");
    expect(plan->compile->executable == "/usr/bin/env" &&
               plan->compile->arguments.size() >= 6 &&
               plan->compile->arguments[0] == "g++" &&
               plan->compile->arguments[1] == "-std=gnu++17",
           "compile sandbox expands the manifest compiler argv");
    expect(plan->compile->time_limit_ms == 5000, "compile time limit is compile_time_limit_ms");
  }
  if (plan->run.has_value()) {
    expect(plan->run->executable == "/work/solution" &&
               plan->run->kafel_policy.find("cpp_run") != std::string::npos,
           "run sandbox executes the built binary under the language run policy");
    expect(plan->run->extra_mounts.size() == 1 &&
               plan->run->extra_mounts[0].read_only &&
               plan->run->extra_mounts[0].target == "/data/input",
           "student run sandbox mounts only input, never the answer");
    for (const auto& mount : plan->run->extra_mounts) {
      expect(mount.target != "/data/answer" && mount.target != "/data/output",
             "student run sandbox has no answer or expected-output mount");
    }
    expect(plan->run->scratch_dir == request.scratch_dir + "/student" &&
               plan->checker->scratch_dir == request.scratch_dir + "/checker" &&
               plan->run->scratch_dir != plan->checker->scratch_dir,
           "student and checker sandboxes use separate scratch mounts");
    bool checker_has_answer = false;
    bool checker_has_output = false;
    for (const auto& mount : plan->checker->extra_mounts) {
      checker_has_answer = checker_has_answer || mount.target == "/data/answer";
      checker_has_output = checker_has_output || mount.target == "/data/output";
    }
    expect(checker_has_answer && checker_has_output,
           "checker sandbox mounts answer and student output read-only");
  }
  if (plan->checker.has_value()) {
    expect(plan->checker->role == SandboxRole::checker &&
               plan->checker->executable == "/tools/checker" &&
               plan->checker->arguments.size() == 3 &&
               plan->checker->arguments[0] == "/data/input" &&
               plan->checker->arguments[1] == "/data/output" &&
               plan->checker->arguments[2] == "/data/answer",
           "checker runs in its own sandbox with testlib argv");
    expect(plan->checker->kafel_policy.find("POLICY checker") != std::string::npos,
           "checker sandbox uses the checker Kafel policy");
    for (const auto& mount : plan->checker->extra_mounts) {
      expect(mount.read_only, "checker extra mounts are read-only");
    }
  }

  auto interactive = job;
  interactive.task_kind = TaskKind::interactive;
  interactive.checker_kind = CheckerKind::interactive;
  interactive.language = LanguageId::python3_pypy;
  const auto interactive_plan = plan_job(interactive, *manifest, deploy_dir(), request);
  expect(interactive_plan.has_value() && interactive_plan->interactor.has_value() &&
             interactive_plan->run.has_value() &&
             interactive_plan->run->arguments[0] == "pypy3" &&
             interactive_plan->run->extra_mounts.empty() &&
             interactive_plan->interactor->executable == "/tools/interactor" &&
             interactive_plan->interactor->arguments.size() == 2 &&
             interactive_plan->interactor->arguments[0] == "/data/input" &&
             interactive_plan->interactor->arguments[1] == "/data/answer" &&
             interactive_plan->interactor->scratch_dir == request.scratch_dir + "/interactor",
         "interactive plan builds separate interactor sandbox with input and answer arguments");
  expect(interactive_plan.has_value() && interactive_plan->run.has_value() &&
             interactive_plan->run->executable == "/usr/bin/env",
         "interpreted language runs through env with manifest argv");

  auto output_only = job;
  output_only.task_kind = TaskKind::output_only;
  output_only.checker_kind = CheckerKind::token;
  const auto output_plan = plan_job(output_only, *manifest, deploy_dir(), request);
  bool output_only_has_output = false;
  if (output_plan.has_value() && output_plan->checker.has_value()) {
    for (const auto& mount : output_plan->checker->extra_mounts) {
      output_only_has_output = output_only_has_output || mount.target == "/data/output";
    }
  }
  expect(output_plan.has_value() && !output_plan->compile.has_value() &&
             !output_plan->run.has_value() && output_plan->checker.has_value() &&
             output_plan->checker->extra_mounts.size() == 4 && output_only_has_output,
         "output-only plan checks the submitted output without compile/run");

  auto invalid = job;
  invalid.time_limit_ms = 0;
  expect(!plan_job(invalid, *manifest, deploy_dir(), request).has_value(),
         "zero time limit rejected");
  invalid = job;
  invalid.memory_used_limit_mb = 1024;
  expect(!plan_job(invalid, *manifest, deploy_dir(), request).has_value(),
         "used memory above reserved rejected");
  invalid = job;
  invalid.job_id = "job/1";
  expect(!plan_job(invalid, *manifest, deploy_dir(), request).has_value(),
         "job id with slash rejected");
  invalid = std::move(job);
  invalid.language = LanguageId::unspecified;
  expect(!plan_job(invalid, *manifest, deploy_dir(), request).has_value(),
         "unspecified language rejected");
}

class FakeStream : public cms::judge::nsjail::MessageStream {
 public:
  std::vector<cms::judge::nsjail::StreamMessage> messages;
  std::size_t cursor{0};
  std::size_t acknowledged{0};
  std::size_t nacked{0};
  std::int64_t last_nak_delay_ms{-1};
  std::uint64_t extended{0};

  auto next_message() -> cms::Result<std::optional<cms::judge::nsjail::StreamMessage>> override {
    if (cursor >= messages.size()) {
      return std::optional<cms::judge::nsjail::StreamMessage>{};
    }
    return std::optional<cms::judge::nsjail::StreamMessage>{messages[cursor++]};
  }
  auto acknowledge(std::string_view) -> cms::Result<void> override {
    ++acknowledged;
    return {};
  }
  auto extend_progress(std::string_view) -> cms::Result<void> override {
    ++extended;
    return {};
  }
  auto negative_acknowledge(std::string_view, std::int64_t delay_ms) -> cms::Result<void> override {
    ++nacked;
    last_nak_delay_ms = delay_ms;
    return {};
  }
};

class FakeBundles : public cms::judge::nsjail::BundleReader {
 public:
  std::map<std::string, std::string> blobs;
  std::optional<cms::Error> fail_error;

  auto read_bundle(const cms::judge::wire::ObjectRef& ref) -> cms::Result<std::string> override {
    if (fail_error.has_value()) {
      return std::unexpected(*fail_error);
    }
    const auto found = blobs.find(ref.bucket + "/" + ref.key);
    if (found == blobs.end()) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::not_found, "missing fake bundle"));
    }
    return found->second;
  }
};

class FakePublisher : public cms::judge::nsjail::EventPublisher {
 public:
  std::vector<cms::judge::nsjail::PublishedEvent> events;

  auto publish(const cms::judge::nsjail::PublishedEvent& event) -> cms::Result<void> override {
    events.push_back(event);
    return {};
  }
};

class FakeExecutor : public cms::judge::nsjail::SandboxExecutor {
 public:
  int compile_exit{0};
  int run_exit{0};
  int checker_exit{0};
  std::string compile_stderr;
  std::string run_stdout{"42\n"};
  std::string checker_stderr{"ok"};
  int calls{0};
  bool fail_tick{false};
  bool create_compile_binary{true};
  std::vector<cms::judge::nsjail::SandboxRole> roles;
  std::vector<std::string> stdin_files;

  auto execute(const cms::judge::nsjail::SandboxSpec& spec, const Tick& tick)
      -> cms::Result<cms::judge::nsjail::ProcessOutcome> override {
    ++calls;
    roles.push_back(spec.role);
    stdin_files.push_back(spec.stdin_file);
    for (int index = 0; index < 2; ++index) {
      auto ticked = tick();
      if (!ticked.has_value()) {
        return std::unexpected(ticked.error());
      }
    }
    if (fail_tick) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable, "lease lost"));
    }
    auto outcome = cms::judge::nsjail::ProcessOutcome{};
    outcome.time_ms = 12;
    outcome.memory_kb = 1024;
    outcome.cgroup_events_summary = "max=0 oom=0 oom_kill=0";
    if (spec.role == cms::judge::nsjail::SandboxRole::compile) {
      outcome.exit_code = compile_exit;
      outcome.stderr_text = compile_stderr;
      if (compile_exit == 0 && create_compile_binary) {
        std::error_code error;
        std::filesystem::create_directories(spec.scratch_dir, error);
        std::ofstream{std::filesystem::path{spec.scratch_dir} / "solution"} << "binary";
      }
    } else if (spec.role == cms::judge::nsjail::SandboxRole::run) {
      outcome.exit_code = run_exit;
      outcome.stdout_text = run_stdout;
    } else if (spec.role == cms::judge::nsjail::SandboxRole::checker) {
      outcome.exit_code = checker_exit;
      outcome.stderr_text = checker_stderr;
    } else {
      outcome.exit_code = 0;
    }
    return outcome;
  }
};

auto sha256_hex_for_test(std::string_view text) -> std::string {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  constexpr std::string_view HEX = "0123456789abcdef";
  auto out = std::string{};
  for (const auto byte : digest) {
    out.push_back(HEX[(static_cast<unsigned>(byte) >> 4U) & 0x0FU]);
    out.push_back(HEX[byte & 0x0FU]);
  }
  return out;
}

auto make_worker_job(std::string_view job_id, std::string_view source, std::string_view archive)
    -> cms::judge::wire::JudgeJob {
  auto job = cms::judge::wire::JudgeJob{};
  job.job_id = std::string{job_id};
  job.job_kind = cms::judge::wire::JudgeJobKind::submission;
  job.submission_id = "01950000-0000-7000-8000-000000000002";
  job.run_id = "01950000-0000-7000-8000-000000000003";
  job.task_ref = cms::judge::wire::TaskVersionRef{.task_id = "sum-array", .task_version = 1};
  job.task_kind = cms::judge::wire::TaskKind::batch;
  job.checker_kind = cms::judge::wire::CheckerKind::testlib;
  job.language = cms::judge::wire::LanguageId::cpp17;
  job.source_ref = cms::judge::wire::ObjectRef{.bucket = "submissions", .key = "source",
                                               .sha256_hex = sha256_hex_for_test(source),
                                               .size_bytes = static_cast<std::int64_t>(source.size())};
  job.task_archive_ref = cms::judge::wire::ObjectRef{
      .bucket = "tasks",
      .key = "bundle.tar",
      .sha256_hex = sha256_hex_for_test(archive),
      .size_bytes = static_cast<std::int64_t>(archive.size())};
  job.time_limit_ms = 2000;
  job.memory_used_limit_mb = 256;
  job.memory_reserved_limit_mb = 512;
  job.compile_time_limit_ms = 5000;
  job.compile_memory_limit_mb = 1024;
  job.output_limit_bytes = 65536;
  job.max_binary_bytes = 1048576;
  job.fail_fast_subtask = true;
  job.scoring_mode = cms::judge::wire::ScoringMode::best_per_subtask;
  job.request_id = "req-w";
  job.traceparent = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
  return job;
}

void test_worker_job_id_validation() {
  using namespace cms::judge::nsjail;
  using namespace cms::judge::wire;
  TempDirectory root("jobid");
  auto manifest = load_polyglot_manifest(deploy_dir() / "languages.json");
  expect(manifest.has_value(), "job-id test manifest loads");
  if (!manifest.has_value()) {
    return;
  }
  const auto scratch_root = root.path / "scratch";
  std::filesystem::create_directories(scratch_root);
  const auto sentinel_in_scratch = scratch_root / "sentinel.txt";
  const auto sentinel_outside = root.path / "outside-sentinel.txt";
  const auto victim_dir = root.path / "victim";
  std::filesystem::create_directories(victim_dir);
  const auto victim_file = victim_dir / "keep.txt";
  {
    std::ofstream{sentinel_in_scratch} << "keep";
    std::ofstream{sentinel_outside} << "keep";
    std::ofstream{victim_file} << "keep";
  }
  auto config = WorkerConfig{.ack_wait_ns = 3,
                             .scratch_root = scratch_root.string(),
                             .deploy_dir = deploy_dir().string(),
                             .manifest = *manifest,
                             .outside_uid = test_sandbox_uid(),
                             .outside_gid = test_sandbox_gid()};
  const auto source = std::string{"int main() { return 0; }\n"};
  const auto archive = tar_archive({tar_entry("input.txt", "1\n", '0'),
                                    tar_entry("answer.txt", "1\n", '0')});
  const auto archive_text =
      std::string{reinterpret_cast<const char*>(archive.data()), archive.size()};
  auto check_rejected = [&](std::string_view label, std::string_view subject,
                            const JudgeJob& rejected_job) {
    auto stream = FakeStream{};
    stream.messages.push_back(StreamMessage{.subject = std::string{subject},
                                            .payload = encode_judge_job(rejected_job),
                                            .ack_token = "ack-reject",
                                            .delivery_count = 1});
    auto bundles = FakeBundles{};
    auto executor = FakeExecutor{};
    auto publisher = FakePublisher{};
    auto worker = JudgeWorker{config, stream, bundles, executor, publisher};
    auto polled = worker.poll_once();
    expect(!polled.has_value(), label);
    expect(stream.acknowledged == 0 && publisher.events.empty(),
           "rejected message is not acknowledged and publishes no event");
    expect(std::filesystem::exists(sentinel_in_scratch) &&
               std::filesystem::exists(sentinel_outside) &&
               std::filesystem::exists(victim_file) && std::filesystem::exists(scratch_root) &&
               std::filesystem::exists(root.path),
           "rejected message deletes nothing on the filesystem");
  };
  auto base_job = make_worker_job("job-valid", source, archive_text);
  auto empty_job = base_job;
  empty_job.job_id.clear();
  check_rejected("empty job_id is rejected", "cms.judge.jobs.submission", empty_job);
  auto traversal_job = base_job;
  traversal_job.job_id = "../..";
  check_rejected("dot-dot job_id is rejected", "cms.judge.jobs.submission", traversal_job);
  auto single_dot_job = base_job;
  single_dot_job.job_id = ".";
  check_rejected("single-dot job_id is rejected", "cms.judge.jobs.submission", single_dot_job);
  auto nested_traversal_job = base_job;
  nested_traversal_job.job_id = "a/../../escape";
  check_rejected("nested traversal job_id is rejected", "cms.judge.jobs.submission",
                 nested_traversal_job);
  auto absolute_job = base_job;
  absolute_job.job_id = victim_dir.string();
  check_rejected("absolute-path job_id is rejected", "cms.judge.jobs.submission", absolute_job);
  auto slash_job = base_job;
  slash_job.job_id = "sub/dir";
  check_rejected("slash job_id is rejected", "cms.judge.jobs.submission", slash_job);
  auto mismatch_job = base_job;
  mismatch_job.job_kind = JudgeJobKind::submission;
  check_rejected("subject/payload kind mismatch is rejected", "cms.judge.jobs.certify",
                 mismatch_job);
  check_rejected("subject carrying an extra job id token is rejected",
                 "cms.judge.jobs.submission.job-other", base_job);
}

void test_worker_lifecycle() {
  using namespace cms::judge::nsjail;
  using namespace cms::judge::wire;
  expect(sodium_init() >= 0, "libsodium initializes for worker tests");
  TempDirectory root("worker");
  auto manifest = load_polyglot_manifest(deploy_dir() / "languages.json");
  expect(manifest.has_value(), "worker manifest loads");
  if (!manifest.has_value()) {
    return;
  }
  const auto scratch_root = (root.path / "scratch").string();
  auto config = WorkerConfig{.ack_wait_ns = 3,
                             .scratch_root = scratch_root,
                             .deploy_dir = deploy_dir().string(),
                             .manifest = *manifest,
                             .outside_uid = test_sandbox_uid(),
                             .outside_gid = test_sandbox_gid()};
  const auto source = std::string{"int main() { return 0; }\n"};
  const auto archive = tar_archive({tar_entry("input.txt", "1\n", '0'),
                                    tar_entry("answer.txt", "1\n", '0'),
                                    tar_entry("checker", "#!/bin/sh\nexit 0\n", '0'),
                                    tar_entry("score.txt", "50\n", '0')});
  const auto archive_text = std::string{reinterpret_cast<const char*>(archive.data()), archive.size()};
  auto job = make_worker_job("job-w1", source, archive_text);

  auto stream = FakeStream{};
  stream.messages.push_back(StreamMessage{
      .subject = "cms.judge.jobs.submission",
      .payload = encode_judge_job(job),
      .ack_token = "ack-1",
      .delivery_count = 1});
  auto bundles = FakeBundles{};
  bundles.blobs["submissions/source"] = source;
  bundles.blobs["tasks/bundle.tar"] = archive_text;
  auto executor = FakeExecutor{};
  executor.compile_stderr = std::string(70 * 1024, 'w');
  auto publisher = FakePublisher{};
  auto worker = JudgeWorker{config, stream, bundles, executor, publisher};
  auto polled = worker.poll_once();
  expect(polled.has_value() && polled->has_value(), "worker processes one queued job");
  if (polled.has_value() && polled->has_value()) {
    expect(!polled->value().system_failed && polled->value().events_published == 5 &&
               polled->value().acknowledged && stream.acknowledged == 1,
           "worker completes lifecycle and acknowledges after publishing five events");
  }
  expect(stream.extended >= 2, "InProgress heartbeat extends during compile and run");
  const auto expected_stdin =
      (std::filesystem::path{scratch_root} / "job-w1" / "task" / "input.txt").string();
  expect(executor.stdin_files == std::vector<std::string>{"", expected_stdin, ""},
         "run sandbox binds task input.txt to stdin while compile and checker inherit none");
  const auto job_scratch = std::filesystem::path{scratch_root} / "job-w1";
  auto owned_by_sandbox = [&](const std::filesystem::path& path) -> bool {
    struct stat info{};
    if (::stat(path.c_str(), &info) != 0) {
      return false;
    }
    return static_cast<std::uint32_t>(info.st_uid) == test_sandbox_uid() &&
           static_cast<std::uint32_t>(info.st_gid) == test_sandbox_gid();
  };
  auto mode_of = [](const std::filesystem::path& path) -> unsigned {
    struct stat info{};
    if (::stat(path.c_str(), &info) != 0) {
      return 0;
    }
    return static_cast<unsigned>(info.st_mode) & 07777U;
  };
  expect(owned_by_sandbox(job_scratch) && owned_by_sandbox(job_scratch / "student") &&
             owned_by_sandbox(job_scratch / "task") &&
             owned_by_sandbox(job_scratch / "student" / "solution.cpp") &&
             owned_by_sandbox(job_scratch / "student" / "output.txt") &&
             owned_by_sandbox(job_scratch / "task" / "input.txt") &&
             owned_by_sandbox(job_scratch / "task" / "checker"),
         "scratch dirs, task files and student files are owned by the mapped sandbox uid");
  expect((mode_of(job_scratch / "student") & 0700U) == 0700U &&
             (mode_of(job_scratch / "student") & 0002U) == 0U &&
             (mode_of(job_scratch / "task") & 0700U) == 0700U &&
             (mode_of(job_scratch / "task" / "checker") & 0500U) == 0500U &&
             (mode_of(job_scratch / "student" / "solution.cpp") & 0400U) == 0400U &&
             (mode_of(job_scratch / "task" / "input.txt") & 0400U) == 0400U &&
             (mode_of(job_scratch / "task" / "input.txt") & 0002U) == 0U,
         "scratch modes let the mapped outside uid read, execute checkers and write /work");
  expect(publisher.events.size() == 5, "five judge events published");
  auto kinds = std::vector<JudgeEventKind>{};
  for (std::size_t index = 0; index < publisher.events.size(); ++index) {
    const auto& published = publisher.events[index];
    expect(published.subject == "cms.judge.events.submission.job-w1",
           "event subject uses job kind and job id");
    bool has_msg_id = false;
    bool has_trace = false;
    bool has_request = false;
    bool has_proto = false;
    for (const auto& [name, value] : published.headers) {
      (void)value;
      has_msg_id = has_msg_id || name == "Nats-Msg-Id";
      has_trace = has_trace || name == "traceparent";
      has_request = has_request || name == "x-request-id";
      has_proto = has_proto || name == "x-cms-proto-type";
    }
    expect(has_msg_id && has_trace && has_request && has_proto,
           "event carries all mandatory NATS wire headers");
    auto decoded = decode_judge_event(published.payload);
    expect(decoded.has_value() && decoded->job_id == "job-w1" &&
               decoded->event_seq == static_cast<std::int64_t>(index + 1),
           "event decodes with sequential event_seq");
    if (decoded.has_value()) {
      kinds.push_back(decoded->event_kind);
      if (decoded->event_kind == JudgeEventKind::compiled) {
        expect(decoded->compiler_output.size() == MAX_COMPILER_OUTPUT_BYTES,
               "compiler output capped at 64 KiB in published event");
      }
      if (decoded->event_kind == JudgeEventKind::run_finished) {
        expect(decoded->verdict == Verdict::ok && decoded->total_score == 50.0 &&
                   decoded->max_score == 50.0,
               "run_finished carries checker-derived verdict and score");
      }
    }
  }
  expect(kinds == std::vector<JudgeEventKind>{JudgeEventKind::compiling, JudgeEventKind::compiled,
                                               JudgeEventKind::test_finished,
                                               JudgeEventKind::subtask_finished,
                                               JudgeEventKind::run_finished},
         "worker emits the full compile/test/subtask/run event sequence");
  expect(std::filesystem::exists(std::filesystem::path{scratch_root} / "job-w1" / "student" /
                                 "solution.cpp") &&
             std::filesystem::exists(std::filesystem::path{scratch_root} / "job-w1" / "student" /
                                     "output.txt"),
         "worker writes source into the student scratch and captures output");
  expect(std::filesystem::exists(std::filesystem::path{scratch_root} / "job-w1" / "task" /
                                 "input.txt"),
         "worker safely extracts the task archive");

  executor.compile_stderr.clear();
  executor.checker_exit = 1;
  executor.checker_stderr = "wrong answer on test 1";
  auto fail_job = make_worker_job("job-w2", source, archive_text);
  auto fail_stream = FakeStream{};
  fail_stream.messages.push_back(StreamMessage{
      .subject = "cms.judge.jobs.submission",
      .payload = encode_judge_job(fail_job),
      .ack_token = "ack-2",
      .delivery_count = 1});
  auto fail_publisher = FakePublisher{};
  auto failing_worker = JudgeWorker{config, fail_stream, bundles, executor, fail_publisher};
  auto failed_poll = failing_worker.poll_once();
  expect(failed_poll.has_value() && failed_poll->has_value(), "worker handles failing checker");
  if (!fail_publisher.events.empty()) {
    const auto last = decode_judge_event(fail_publisher.events.back().payload);
    expect(last.has_value() && last->event_kind == JudgeEventKind::run_finished &&
               last->verdict == Verdict::wrong_answer &&
               last->message == "wrong answer on test 1",
           "checker exit 1 maps to wrong_answer with the checker message");
  }
  expect(fail_stream.acknowledged == 1, "failed run still acknowledges after publishing");

  const auto bad_archive = tar_archive({tar_entry("answer.txt", "1\n", '0')});
  const auto bad_text =
      std::string{reinterpret_cast<const char*>(bad_archive.data()), bad_archive.size()};
  auto bad_job = make_worker_job("job-w3", source, bad_text);
  auto bad_stream = FakeStream{};
  bad_stream.messages.push_back(StreamMessage{
      .subject = "cms.judge.jobs.submission",
      .payload = encode_judge_job(bad_job),
      .ack_token = "ack-3",
      .delivery_count = 1});
  auto bad_bundles = FakeBundles{};
  bad_bundles.blobs["submissions/source"] = source;
  bad_bundles.blobs["tasks/bundle.tar"] = bad_text;
  auto bad_publisher = FakePublisher{};
  auto bad_worker = JudgeWorker{config, bad_stream, bad_bundles, executor, bad_publisher};
  auto bad_poll = bad_worker.poll_once();
  expect(bad_poll.has_value() && bad_poll->has_value() && bad_poll->value().system_failed &&
             bad_stream.acknowledged == 1 && bad_publisher.events.size() == 1,
         "missing task input publishes system_failed and acknowledges");
  if (!bad_publisher.events.empty()) {
    const auto event = decode_judge_event(bad_publisher.events.back().payload);
    expect(event.has_value() && event->event_kind == JudgeEventKind::system_failed &&
               event->verdict == Verdict::system_failed,
           "system_failed event has the failure verdict");
  }

  auto missing_bundles = FakeBundles{};
  missing_bundles.blobs["tasks/bundle.tar"] = archive_text;
  auto poison_stream = FakeStream{};
  poison_stream.messages.push_back(StreamMessage{
      .subject = "cms.judge.jobs.submission",
      .payload = encode_judge_job(make_worker_job("job-w4", source, archive_text)),
      .ack_token = "ack-4",
      .delivery_count = 1});
  auto poison_publisher = FakePublisher{};
  auto poison_worker =
      JudgeWorker{config, poison_stream, missing_bundles, executor, poison_publisher};
  auto poison_poll = poison_worker.poll_once();
  expect(poison_poll.has_value() && poison_poll->has_value() &&
             poison_poll->value().system_failed && poison_stream.acknowledged == 1,
         "missing source bundle fails closed with system_failed");

  // ADR 0088: retryable ErrorCode::unavailable sends delayed -NAK up to max_deliver, then fails.
  {
    auto retry_bundles = FakeBundles{};
    retry_bundles.fail_error = cms::Error::make(cms::ErrorCode::unavailable, "garage timeout");
    auto retry_stream = FakeStream{};
    retry_stream.messages.push_back(StreamMessage{
        .subject = "cms.judge.jobs.submission",
        .payload = encode_judge_job(make_worker_job("job-retry-1", source, archive_text)),
        .ack_token = "ack-r1",
        .delivery_count = 1});
    retry_stream.messages.push_back(StreamMessage{
        .subject = "cms.judge.jobs.submission",
        .payload = encode_judge_job(make_worker_job("job-retry-2", source, archive_text)),
        .ack_token = "ack-r2",
        .delivery_count = 2});
    retry_stream.messages.push_back(StreamMessage{
        .subject = "cms.judge.jobs.submission",
        .payload = encode_judge_job(make_worker_job("job-retry-3", source, archive_text)),
        .ack_token = "ack-r3",
        .delivery_count = 3});
    auto retry_publisher = FakePublisher{};
    auto retry_config = config;
    retry_config.max_deliver = 3;
    retry_config.retry_delay_ms = 2000;
    auto retry_worker =
        JudgeWorker{retry_config, retry_stream, retry_bundles, executor, retry_publisher};
    const auto attempt1 = retry_worker.poll_once();
    expect(attempt1.has_value() && attempt1->has_value() && attempt1->value().retried &&
               !attempt1->value().system_failed && retry_stream.nacked == 1 &&
               retry_stream.last_nak_delay_ms == 2000 && retry_stream.acknowledged == 0 &&
               retry_publisher.events.empty(),
           "transient unavailable on attempt 1 sends delayed -NAK without system_failed");
    const auto attempt2 = retry_worker.poll_once();
    expect(attempt2.has_value() && attempt2->has_value() && attempt2->value().retried &&
               retry_stream.nacked == 2 && retry_stream.last_nak_delay_ms == 4000 &&
               retry_stream.acknowledged == 0,
           "transient unavailable on attempt 2 backs off exponentially");
    const auto attempt3 = retry_worker.poll_once();
    expect(attempt3.has_value() && attempt3->has_value() && !attempt3->value().retried &&
               attempt3->value().system_failed && retry_stream.acknowledged == 1 &&
               retry_publisher.events.size() == 1,
           "transient unavailable at max_deliver publishes system_failed and acknowledges");

    auto corrupt_bundles = FakeBundles{};
    corrupt_bundles.blobs["submissions/source"] = "corrupted-bytes";
    corrupt_bundles.blobs["tasks/bundle.tar"] = archive_text;
    auto corrupt_stream = FakeStream{};
    corrupt_stream.messages.push_back(StreamMessage{
        .subject = "cms.judge.jobs.submission",
        .payload = encode_judge_job(make_worker_job("job-corrupt", source, archive_text)),
        .ack_token = "ack-corrupt",
        .delivery_count = 1});
    auto corrupt_publisher = FakePublisher{};
    auto corrupt_worker =
        JudgeWorker{retry_config, corrupt_stream, corrupt_bundles, executor, corrupt_publisher};
    const auto corrupt = corrupt_worker.poll_once();
    expect(corrupt.has_value() && corrupt->has_value() && !corrupt->value().retried &&
               corrupt->value().system_failed && corrupt_stream.acknowledged == 1 &&
               corrupt_stream.nacked == 0,
           "terminal SHA-256 conflict fails immediately with system_failed and +ACK");
  }

  auto bad_payload_stream = FakeStream{};
  bad_payload_stream.messages.push_back(StreamMessage{
      .subject = "cms.judge.jobs.submission",
      .payload = {std::byte{0xFF}},
      .ack_token = "ack-5",
      .delivery_count = 1});
  auto bad_payload_worker =
      JudgeWorker{config, bad_payload_stream, bundles, executor, publisher};
  auto poison_decode = bad_payload_worker.poll_once();
  expect(!poison_decode.has_value() && bad_payload_stream.acknowledged == 0,
         "undecodable job payload is not acknowledged");

  expect(load_worker_config("relative/scratch", deploy_dir().string(), 180'000'000'000LL).has_value() == false,
         "relative scratch root rejected");
  expect(load_worker_config(scratch_root, deploy_dir().string(), 2).has_value() == false,
         "ack wait below 3ns rejected");
  auto loaded = load_worker_config(scratch_root, deploy_dir().string(), 180'000'000'000LL);
  expect(loaded.has_value() && loaded->manifest.languages.size() == POLYGLOT_PROFILE_COUNT,
         "worker config loads manifest and validates bundle");

  auto bad_path = NsjailExecutor::create(NsjailExecutorConfig{
      .nsjail_path = "nsjail",
      .cgroup_root = root.path.string(),
      .config_directory = (root.path / "config").string(),
      .cgroup_cpu_percent = 100});
  expect(!bad_path.has_value() && bad_path.error().code == cms::ErrorCode::invalid_argument,
         "relative nsjail path rejected instead of PATH lookup");
  auto missing_binary = NsjailExecutor::create(NsjailExecutorConfig{
      .nsjail_path = "/nonexistent/nsjail",
      .cgroup_root = root.path.string(),
      .config_directory = (root.path / "config").string(),
      .cgroup_cpu_percent = 100});
  expect(!missing_binary.has_value() && missing_binary.error().code == cms::ErrorCode::unavailable,
         "missing configured nsjail binary fails closed");

  auto zero_uid = NsjailExecutor::create(NsjailExecutorConfig{
      .nsjail_path = "/bin/sh",
      .cgroup_root = root.path.string(),
      .config_directory = (root.path / "config").string(),
      .cgroup_cpu_percent = 100,
      .outside_uid = 0,
      .outside_gid = 10001});
  expect(!zero_uid.has_value() && zero_uid.error().code == cms::ErrorCode::invalid_argument,
         "NsjailExecutor rejects outside_uid=0");

  const auto cgroup_root = root.path / "cgroup";
  std::filesystem::create_directories(cgroup_root);
  const auto fake_nsjail = root.path / "fake-nsjail.sh";
  {
    std::ofstream script{fake_nsjail};
    script << "#!/bin/sh\n"
           << "PROCS=\"" << (cgroup_root / "job-exec-run" / "cgroup.procs").string() << "\"\n"
           << "if [ -f \"$PROCS\" ]; then cat \"$PROCS\"; else echo missing-procs; fi\n"
           << "cat\n"
           << "if grep -q 'outside_id: \"10001\"' \"$2\" && ! grep -q 'use_cgroupv2: true' \"$2\"; then\n"
           << "  echo config-ok\n"
           << "fi\n"
           << "exit 0\n";
  }
  std::filesystem::permissions(fake_nsjail,
                               std::filesystem::perms::owner_all |
                                   std::filesystem::perms::group_read |
                                   std::filesystem::perms::group_exec,
                               std::filesystem::perm_options::replace);
  auto real_executor = NsjailExecutor::create(NsjailExecutorConfig{
      .nsjail_path = fake_nsjail.string(),
      .cgroup_root = cgroup_root.string(),
      .config_directory = (root.path / "nsjail-config").string(),
      .cgroup_cpu_percent = 100,
      .outside_uid = 10001,
      .outside_gid = 10001});
  expect(real_executor.has_value(), "NsjailExecutor accepts an absolute executable path");
  if (real_executor.has_value()) {
    auto policy = load_kafel_policy(deploy_dir() / "kafel", "cpp.run.kafel");
    if (policy.has_value()) {
      auto spec = SandboxSpec{};
      spec.role = SandboxRole::run;
      spec.job_id = "job-exec";
      spec.sandbox_profile_version = "v1";
      spec.scratch_dir = (root.path / "exec-scratch").string();
      std::filesystem::create_directories(spec.scratch_dir);
      spec.executable = "/work/solution";
      const auto stdin_file = root.path / "input.txt";
      {
        std::ofstream{stdin_file} << "stdin-line\n";
      }
      spec.stdin_file = stdin_file.string();
      spec.limits = ResourceLimits{.address_space_bytes = 64LL * BYTES_PER_MIB,
                                   .processes = 4,
                                   .file_size_bytes = 1024,
                                   .open_files = 16,
                                   .cpu_time_seconds = 2};
      spec.time_limit_ms = 2000;
      spec.memory_limit_bytes = 64LL * BYTES_PER_MIB;
      spec.output_limit_bytes = 1024;
      spec.max_binary_bytes = 1024;
      spec.kafel_policy = policy->text;
      std::size_t ticks = 0;
      auto outcome = real_executor->execute(spec, [&ticks]() -> cms::Result<void> {
        ++ticks;
        return {};
      });
      expect(outcome.has_value() && outcome->exit_code == 0 &&
                 outcome->stdout_text.find("missing-procs") == std::string::npos &&
                 outcome->stdout_text.find("stdin-line") != std::string::npos &&
                 outcome->stdout_text.find("config-ok") != std::string::npos && ticks >= 1,
             "NsjailExecutor attaches child PID to cgroup.procs, binds stdin and disables implicit "
             "UID 0/nested cgroup");
      expect(!std::filesystem::exists(cgroup_root / "job-exec-run"),
             "NsjailExecutor removes its cgroup child directory after the phase");
      expect(!std::filesystem::exists(root.path / "nsjail-config" / "cms-run-job-exec.cfg"),
             "NsjailExecutor removes the rendered config after the phase");
    }
  }
}

void test_worker_interpreted_and_binary_check() {
  using namespace cms::judge::nsjail;
  using namespace cms::judge::wire;
  expect(sodium_init() >= 0, "libsodium initializes for interpreted worker tests");
  TempDirectory root("worker-interpreted");
  auto manifest = load_polyglot_manifest(deploy_dir() / "languages.json");
  expect(manifest.has_value(), "interpreted worker manifest loads");
  if (!manifest.has_value()) {
    return;
  }
  const auto scratch_root = (root.path / "scratch").string();
  auto config = WorkerConfig{.ack_wait_ns = 3,
                             .scratch_root = scratch_root,
                             .deploy_dir = deploy_dir().string(),
                             .manifest = *manifest,
                             .outside_uid = test_sandbox_uid(),
                             .outside_gid = test_sandbox_gid()};
  const auto source = std::string{"print(42)\n"};
  const auto archive = tar_archive({tar_entry("input.txt", "1\n", '0'),
                                    tar_entry("answer.txt", "42\n", '0'),
                                    tar_entry("checker", "#!/bin/sh\nexit 0\n", '0'),
                                    tar_entry("score.txt", "50\n", '0')});
  const auto archive_text =
      std::string{reinterpret_cast<const char*>(archive.data()), archive.size()};
  auto bundles = FakeBundles{};
  bundles.blobs["submissions/source"] = source;
  bundles.blobs["tasks/bundle.tar"] = archive_text;

  auto python_job = make_worker_job("job-py1", source, archive_text);
  python_job.language = LanguageId::python3_cpython;
  auto python_stream = FakeStream{};
  python_stream.messages.push_back(StreamMessage{
      .subject = "cms.judge.jobs.submission",
      .payload = encode_judge_job(python_job),
      .ack_token = "ack-py1",
      .delivery_count = 1});
  auto python_executor = FakeExecutor{};
  auto python_publisher = FakePublisher{};
  auto python_worker =
      JudgeWorker{config, python_stream, bundles, python_executor, python_publisher};
  auto python_poll = python_worker.poll_once();
  expect(python_poll.has_value() && python_poll->has_value(), "interpreted job processes once");
  if (python_poll.has_value() && python_poll->has_value()) {
    expect(!python_poll->value().system_failed && python_poll->value().events_published == 5 &&
               python_poll->value().acknowledged,
           "interpreted job without binary_name completes the full lifecycle");
  }
  expect(python_executor.roles ==
             std::vector<SandboxRole>{SandboxRole::compile, SandboxRole::run,
                                      SandboxRole::checker},
         "interpreted job compiles, runs and checks without a compiled binary");
  expect(python_publisher.events.size() == 5, "interpreted job publishes five events");
  if (!python_publisher.events.empty()) {
    const auto last = decode_judge_event(python_publisher.events.back().payload);
    expect(last.has_value() && last->event_kind == JudgeEventKind::run_finished &&
               last->verdict == Verdict::ok,
           "interpreted run finishes ok");
  }

  auto native_job = make_worker_job("job-native1", source, archive_text);
  auto native_stream = FakeStream{};
  native_stream.messages.push_back(StreamMessage{
      .subject = "cms.judge.jobs.submission",
      .payload = encode_judge_job(native_job),
      .ack_token = "ack-native1",
      .delivery_count = 1});
  auto missing_executor = FakeExecutor{};
  missing_executor.create_compile_binary = false;
  auto missing_publisher = FakePublisher{};
  auto missing_worker =
      JudgeWorker{config, native_stream, bundles, missing_executor, missing_publisher};
  auto missing_poll = missing_worker.poll_once();
  expect(missing_poll.has_value() && missing_poll->has_value() &&
             missing_poll->value().system_failed && missing_poll->value().acknowledged,
         "native job with no compiled binary fails with system_failed");
  expect(missing_executor.roles == std::vector<SandboxRole>{SandboxRole::compile},
         "native missing binary stops before running the student");
  expect(missing_publisher.events.size() == 3, "native missing binary publishes three events");
  if (!missing_publisher.events.empty()) {
    const auto last = decode_judge_event(missing_publisher.events.back().payload);
    expect(last.has_value() && last->event_kind == JudgeEventKind::system_failed &&
               last->message == "compilation produced no binary",
           "native missing binary event names the failure");
  }
}

void test_scratch_root_access() {
  using namespace cms::judge::nsjail;
  TempDirectory root("scratch-root");
  const auto scratch = root.path / "scratch";
  std::filesystem::create_directories(scratch);
  std::filesystem::permissions(scratch,
                               std::filesystem::perms::owner_all |
                                   std::filesystem::perms::group_read |
                                   std::filesystem::perms::group_exec,
                               std::filesystem::perm_options::replace);
  const auto prepared = ensure_scratch_root_access(scratch.string());
  auto error = std::error_code{};
  const auto perms = std::filesystem::status(scratch, error).permissions();
  expect(prepared.has_value() && !error &&
             (perms & std::filesystem::perms::others_read) ==
                 std::filesystem::perms::others_read &&
             (perms & std::filesystem::perms::others_exec) ==
                 std::filesystem::perms::others_exec &&
             (perms & std::filesystem::perms::owner_all) == std::filesystem::perms::owner_all &&
             (perms & std::filesystem::perms::others_write) == std::filesystem::perms::none,
         "scratch root becomes traversable by the mapped sandbox uid without world write");
  expect(!ensure_scratch_root_access("relative/scratch").has_value(),
         "relative scratch root is rejected when preparing access");
  const auto file = root.path / "not-dir";
  {
    std::ofstream{file} << "x";
  }
  expect(!ensure_scratch_root_access(file.string()).has_value(),
         "non-directory scratch root is rejected when preparing access");
}

}  // namespace

auto main() -> int {
  try {
    test_wire_protocol();
    test_kafel_and_manifest();
    test_nsjail_sandbox();
    test_archive();
    test_cgroup();
    test_olympiad_and_heartbeat();
    test_job_plan();
    test_worker_lifecycle();
    test_scratch_root_access();
    test_worker_interpreted_and_binary_check();
    test_worker_job_id_validation();
  } catch (const std::exception& error) {
    std::cerr << "uncaught exception: " << error.what() << '\n';
    return 1;
  }
  if (g_failures != 0) {
    std::cerr << g_failures << " judge runner test(s) failed\n";
    return 1;
  }
  std::cout << "cms_judge_runner_tests: all checks passed\n";
  return 0;
}
