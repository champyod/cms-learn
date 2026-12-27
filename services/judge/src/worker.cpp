#include <cms/judge/worker.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <sodium.h>

#include <cms/bus/nats_bus.hpp>
#include <cms/judge/archive.hpp>
#include <cms/judge/cgroup.hpp>
#include <cms/judge/heartbeat.hpp>

namespace cms::judge::nsjail {
namespace {

constexpr std::size_t MAX_STDERR_CAPTURE_BYTES = 1024U * 1024U;
constexpr std::size_t READ_CHUNK_BYTES = 8192;
constexpr std::uint64_t POLL_INTERVAL_MS = 50;

auto sha256_hex(std::string_view text) -> std::string {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(),
                     text.empty() ? nullptr
                                  : reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                            '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  auto out = std::string{};
  out.reserve(digest.size() * 2U);
  for (const unsigned char byte : digest) {
    const auto value = static_cast<unsigned int>(byte);
    out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[value & 0x0FU]);
  }
  return out;
}

auto is_sha256_hex(std::string_view text) noexcept -> bool {
  if (text.size() != 64) {
    return false;
  }
  for (const char ch : text) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return false;
    }
  }
  return true;
}

auto now_epoch_ms() -> std::int64_t {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

auto is_safe_absolute_path(std::string_view path) noexcept -> bool {
  if (path.empty() || path.front() != '/' || path.find('\0') != std::string_view::npos ||
      path.find("..") != std::string_view::npos) {
    return false;
  }
  return true;
}

auto write_file(const std::filesystem::path& path, std::string_view data,
                bool is_executable = false) -> Result<void> {
  auto error = std::error_code{};
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot create parent directory: " + error.message()));
  }
  auto stream = std::ofstream{path, std::ios::binary | std::ios::trunc};
  if (!stream) {
    return std::unexpected(Error::make(ErrorCode::internal, "cannot write file: " + path.string()));
  }
  if (!data.empty()) {
    stream.write(data.data(), static_cast<std::streamsize>(data.size()));
  }
  stream.flush();
  if (!stream) {
    return std::unexpected(Error::make(ErrorCode::internal, "cannot write file: " + path.string()));
  }
  stream.close();
  constexpr auto FILE_PERMISSIONS = std::filesystem::perms::owner_read |
                                    std::filesystem::perms::owner_write |
                                    std::filesystem::perms::group_read;
  constexpr auto EXECUTABLE_PERMISSIONS =
      FILE_PERMISSIONS | std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec;
  std::filesystem::permissions(path, is_executable ? EXECUTABLE_PERMISSIONS : FILE_PERMISSIONS,
                               std::filesystem::perm_options::replace, error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot set file mode: " + error.message()));
  }
  return {};
}

auto set_scratch_owner(const std::filesystem::path& path, std::uint32_t uid,
                       std::uint32_t gid) -> Result<void> {
  if (::chown(path.c_str(), static_cast<uid_t>(uid), static_cast<gid_t>(gid)) != 0) {
    return std::unexpected(Error::make(
        ErrorCode::internal,
        "cannot set scratch ownership: " + path.string() + ": " +
            std::error_code(errno, std::generic_category()).message()));
  }
  return {};
}

auto set_scratch_owner_tree(const std::filesystem::path& root, std::uint32_t uid,
                            std::uint32_t gid) -> Result<void> {
  if (auto owned = set_scratch_owner(root, uid, gid); !owned.has_value()) {
    return owned;
  }
  auto error = std::error_code{};
  auto iterator = std::filesystem::recursive_directory_iterator(root, error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot walk scratch directory: " + error.message()));
  }
  const auto end = std::filesystem::recursive_directory_iterator{};
  while (iterator != end) {
    if (auto owned = set_scratch_owner(iterator->path(), uid, gid); !owned.has_value()) {
      return owned;
    }
    iterator.increment(error);
    if (error) {
      return std::unexpected(Error::make(ErrorCode::internal,
                                         "cannot walk scratch directory: " + error.message()));
    }
  }
  return {};
}

auto write_scratch_file(const std::filesystem::path& path, std::string_view data,
                        std::uint32_t uid, std::uint32_t gid) -> Result<void> {
  if (auto written = write_file(path, data); !written.has_value()) {
    return written;
  }
  return set_scratch_owner(path, uid, gid);
}

auto read_file(const std::filesystem::path& path) -> Result<std::string> {
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream) {
    return std::unexpected(Error::make(ErrorCode::not_found, "file cannot be opened: " + path.string()));
  }
  auto out = std::string{};
  auto buffer = std::array<char, 4096>{};
  while (stream) {
    stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = stream.gcount();
    if (count > 0) {
      out.append(buffer.data(), static_cast<std::size_t>(count));
    }
    if (out.size() > MAX_STDERR_CAPTURE_BYTES) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "file exceeds 1 MiB"));
    }
  }
  return out;
}

auto read_score_file(const std::filesystem::path& path) -> std::int64_t {
  auto text = read_file(path);
  if (!text.has_value()) {
    return DEFAULT_SUBTASK_MAX_SCORE;
  }
  auto trimmed = std::string_view{*text};
  while (!trimmed.empty() && (trimmed.back() == '\n' || trimmed.back() == '\r' || trimmed.back() == ' ')) {
    trimmed.remove_suffix(1);
  }
  auto value = 0.0;
  const auto parsed = std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != trimmed.data() + trimmed.size() ||
      !std::isfinite(value) || value <= 0.0) {
    return DEFAULT_SUBTASK_MAX_SCORE;
  }
  return static_cast<std::int64_t>(value);
}

auto read_verified_bundle(BundleReader& reader, const wire::ObjectRef& ref, std::size_t max_bytes)
    -> Result<std::string> {
  if (ref.bucket.empty() || ref.key.empty() || !is_sha256_hex(ref.sha256_hex) ||
      ref.size_bytes < 0 ||
      static_cast<std::uint64_t>(ref.size_bytes) > static_cast<std::uint64_t>(max_bytes)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "bundle ObjectRef is malformed"));
  }
  auto bytes = reader.read_bundle(ref);
  if (!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  if (static_cast<std::uint64_t>(bytes->size()) !=
      static_cast<std::uint64_t>(ref.size_bytes)) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "bundle size does not match its ObjectRef"));
  }
  if (sha256_hex(*bytes) != ref.sha256_hex) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "bundle SHA-256 does not match its ObjectRef"));
  }
  return bytes;
}

auto validate_worker_job_id(std::string_view job_id) -> Result<void> {
  if (job_id.empty() || job_id.size() > 128) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "judge job_id must be 1..128 bytes"));
  }
  for (const char ch : job_id) {
    const auto allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    if (!allowed) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "judge job_id contains a forbidden path or subject character"));
    }
  }
  if (job_id == "." || job_id == "..") {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "judge job_id cannot be a dot path segment"));
  }
  return {};
}

auto scratch_directory_for(const WorkerConfig& config, std::string_view job_id) -> Result<std::filesystem::path> {
  auto root = std::filesystem::path{config.scratch_root}.lexically_normal();
  auto scratch = (root / std::string{job_id}).lexically_normal();
  if (scratch == root || scratch.parent_path() != root) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "job scratch path escapes the scratch root"));
  }
  return scratch;
}

auto make_event_header(const wire::JudgeJob& job, const wire::JudgeEvent& event)
    -> Result<std::vector<std::pair<std::string, std::string>>> {
  auto subject = wire::build_judge_event_subject(job.job_kind, job.job_id);
  if (!subject.has_value()) {
    return std::unexpected(subject.error());
  }
  auto traceparent = job.traceparent;
  auto request_id = job.request_id;
  if (request_id.empty()) {
    request_id = "cms-judge-worker";
  }
  if (traceparent.empty()) {
    traceparent = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
  }
  const auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
      .msg_id = job.job_id + ":" + std::to_string(event.event_seq),
      .traceparent = traceparent,
      .request_id = request_id,
      .proto_type = std::string{wire::JUDGE_EVENT_PROTO_TYPE},
  });
  if (!headers.has_value()) {
    return std::unexpected(headers.error());
  }
  return headers;
}

struct PipeCapture {
  int fd{-1};
  std::string data;
  std::size_t limit{0};
  bool exceeded{false};
};

auto read_available(PipeCapture& capture) -> bool {
  auto buffer = std::array<char, READ_CHUNK_BYTES>{};
  while (capture.fd >= 0) {
    const auto count = ::read(capture.fd, buffer.data(), buffer.size());
    if (count > 0) {
      const auto size = static_cast<std::size_t>(count);
      if (capture.data.size() < capture.limit) {
        const auto room = capture.limit - capture.data.size();
        const auto kept = std::min(room, size);
        capture.data.append(buffer.data(), kept);
        if (kept < size) {
          capture.exceeded = true;
        }
      } else {
        capture.exceeded = true;
      }
      continue;
    }
    if (count == 0) {
      ::close(capture.fd);
      capture.fd = -1;
      return true;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return true;
    }
    if (errno == EINTR) {
      continue;
    }
    ::close(capture.fd);
    capture.fd = -1;
    return false;
  }
  return true;
}

auto redirect_to_pipe(int write_fd, int target_fd) -> void {
  while (::dup2(write_fd, target_fd) < 0 && errno == EINTR) {
  }
}

auto redirect_stdin(const std::string& path) -> bool {
  const auto fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  while (::dup2(fd, STDIN_FILENO) < 0) {
    if (errno != EINTR) {
      ::close(fd);
      return false;
    }
  }
  ::close(fd);
  return true;
}

auto current_steady_ms(const std::chrono::steady_clock::time_point& start) -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

}  // namespace

auto publish_judge_event(EventPublisher& publisher, const wire::JudgeJob& job,
                         wire::JudgeEvent event) -> Result<void> {
  event.job_id = job.job_id;
  event.job_kind = job.job_kind;
  event.submission_id = job.submission_id;
  event.run_id = job.run_id;
  if (event.request_id.empty()) {
    event.request_id = job.request_id;
  }
  if (event.traceparent.empty()) {
    event.traceparent = job.traceparent;
  }
  wire::apply_event_caps(event);
  auto subject = wire::build_judge_event_subject(job.job_kind, job.job_id);
  if (!subject.has_value()) {
    return std::unexpected(subject.error());
  }
  auto headers = make_event_header(job, event);
  if (!headers.has_value()) {
    return std::unexpected(headers.error());
  }
  return publisher.publish(PublishedEvent{
      .subject = *subject,
      .headers = std::move(*headers),
      .payload = wire::encode_judge_event(event),
  });
}

NsjailExecutor::NsjailExecutor(NsjailExecutorConfig config) noexcept
    : config_(std::move(config)) {}

auto NsjailExecutor::create(NsjailExecutorConfig config) -> Result<NsjailExecutor> {
  if (!is_safe_absolute_path(config.nsjail_path)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "nsjail_path must be an absolute path"));
  }
  if (::access(config.nsjail_path.c_str(), X_OK) != 0) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "nsjail binary is not executable at configured path " + config.nsjail_path));
  }
  if (!is_safe_absolute_path(config.cgroup_root) ||
      !std::filesystem::is_directory(config.cgroup_root)) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cgroup_root must be an existing absolute directory"));
  }
  if (!is_safe_absolute_path(config.config_directory)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "config_directory must be absolute"));
  }
  if (config.cgroup_cpu_percent == 0 || config.cgroup_cpu_percent > 100) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "cgroup_cpu_percent must be in 1..100"));
  }
  if (config.outside_uid == 0 || config.outside_gid == 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "outside_uid and outside_gid must be non-zero"));
  }
  return NsjailExecutor{std::move(config)};
}

auto NsjailExecutor::execute(const SandboxSpec& spec, const Tick& tick) -> Result<ProcessOutcome> {
  const auto cgroup_name = spec.job_id + "-" + std::string{sandbox_role_token(spec.role)};
  auto effective_spec = spec;
  if (effective_spec.outside_uid == DEFAULT_SANDBOX_OUTSIDE_UID &&
      config_.outside_uid != DEFAULT_SANDBOX_OUTSIDE_UID) {
    effective_spec.outside_uid = config_.outside_uid;
  }
  if (effective_spec.outside_gid == DEFAULT_SANDBOX_OUTSIDE_GID &&
      config_.outside_gid != DEFAULT_SANDBOX_OUTSIDE_GID) {
    effective_spec.outside_gid = config_.outside_gid;
  }
  if (effective_spec.cgroupv2_mount.empty()) {
    effective_spec.cgroupv2_mount = config_.cgroup_root;
  }
  if (effective_spec.cgroup_mem_parent.empty()) {
    effective_spec.cgroup_mem_parent = cgroup_name;
  }
  // Parent creates the delegated CgroupV2 directory and attaches the child PID before execv, so
  // disabling nsjail's own nested cgroup avoids detached accounting and cgroup v2 EBUSY conflicts.
  effective_spec.use_cgroupv2 = false;
  auto config_text = render_nsjail_config(effective_spec);
  if (!config_text.has_value()) {
    return std::unexpected(config_text.error());
  }
  auto error = std::error_code{};
  std::filesystem::create_directories(config_.config_directory, error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot create nsjail config directory: " + error.message()));
  }
  const auto config_path =
      std::filesystem::path{config_.config_directory} /
      ("cms-" + std::string{sandbox_role_token(effective_spec.role)} + "-" +
       effective_spec.job_id + ".cfg");
  auto config_written = write_file(config_path, *config_text);
  if (!config_written.has_value()) {
    return std::unexpected(config_written.error());
  }
  auto cgroup = CgroupV2::create(config_.cgroup_root, cgroup_name,
                                 static_cast<std::uint64_t>(effective_spec.memory_limit_bytes),
                                 config_.cgroup_cpu_percent,
                                 static_cast<std::uint32_t>(effective_spec.limits.processes));
  if (!cgroup.has_value()) {
    auto cleanup_error = std::error_code{};
    std::filesystem::remove(config_path, cleanup_error);
    return std::unexpected(cgroup.error());
  }
  auto argv = build_nsjail_argv(config_path.string(), effective_spec);
  if (!argv.has_value()) {
    auto cleanup_error = std::error_code{};
    std::filesystem::remove(config_path, cleanup_error);
    return std::unexpected(argv.error());
  }
  (*argv)[0] = config_.nsjail_path;
  auto stdout_pipe = std::array<int, 2>{-1, -1};
  auto stderr_pipe = std::array<int, 2>{-1, -1};
  auto sync_pipe = std::array<int, 2>{-1, -1};
  if (::pipe(stdout_pipe.data()) != 0 || ::pipe(stderr_pipe.data()) != 0 ||
      ::pipe(sync_pipe.data()) != 0) {
    if (stdout_pipe[0] >= 0) {
      ::close(stdout_pipe[0]);
      ::close(stdout_pipe[1]);
    }
    if (stderr_pipe[0] >= 0) {
      ::close(stderr_pipe[0]);
      ::close(stderr_pipe[1]);
    }
    if (sync_pipe[0] >= 0) {
      ::close(sync_pipe[0]);
      ::close(sync_pipe[1]);
    }
    auto cleanup_error = std::error_code{};
    std::filesystem::remove(config_path, cleanup_error);
    return std::unexpected(Error::make(ErrorCode::unavailable, "cannot create sandbox pipes"));
  }
  const auto child = ::fork();
  if (child < 0) {
    ::close(stdout_pipe[0]);
    ::close(stdout_pipe[1]);
    ::close(stderr_pipe[0]);
    ::close(stderr_pipe[1]);
    ::close(sync_pipe[0]);
    ::close(sync_pipe[1]);
    auto cleanup_error = std::error_code{};
    std::filesystem::remove(config_path, cleanup_error);
    return std::unexpected(Error::make(ErrorCode::unavailable, "cannot fork nsjail"));
  }
  if (child == 0) {
    ::setpgid(0, 0);
    ::close(sync_pipe[1]);
    char go = 0;
    const auto synced = ::read(sync_pipe[0], &go, 1);
    ::close(sync_pipe[0]);
    if (synced != 1 || go != '1') {
      ::_exit(126);
    }
    redirect_to_pipe(stdout_pipe[1], STDOUT_FILENO);
    redirect_to_pipe(stderr_pipe[1], STDERR_FILENO);
    ::close(stdout_pipe[0]);
    ::close(stdout_pipe[1]);
    ::close(stderr_pipe[0]);
    ::close(stderr_pipe[1]);
    if (!effective_spec.stdin_file.empty() && !redirect_stdin(effective_spec.stdin_file)) {
      ::_exit(124);
    }
    auto pointers = std::vector<char*>{};
    pointers.reserve(argv->size() + 1);
    for (auto& argument : *argv) {
      pointers.push_back(argument.data());
    }
    pointers.push_back(nullptr);
    ::execv(config_.nsjail_path.c_str(), pointers.data());
    ::_exit(127);
  }
  ::close(stdout_pipe[1]);
  ::close(stderr_pipe[1]);
  ::close(sync_pipe[0]);
  auto attached = cgroup->attach_process(static_cast<std::int32_t>(child));
  if (!attached.has_value()) {
    ::close(sync_pipe[1]);
    ::close(stdout_pipe[0]);
    ::close(stderr_pipe[0]);
    ::kill(-child, SIGKILL);
    ::waitpid(child, nullptr, 0);
    auto cleanup_error = std::error_code{};
    std::filesystem::remove(config_path, cleanup_error);
    return std::unexpected(attached.error());
  }
  const char go = '1';
  const auto released = ::write(sync_pipe[1], &go, 1);
  ::close(sync_pipe[1]);
  if (released != 1) {
    ::close(stdout_pipe[0]);
    ::close(stderr_pipe[0]);
    ::kill(-child, SIGKILL);
    ::waitpid(child, nullptr, 0);
    auto cleanup_error = std::error_code{};
    std::filesystem::remove(config_path, cleanup_error);
    return std::unexpected(Error::make(ErrorCode::unavailable, "cannot release sandbox child"));
  }
  const auto nonblocking = static_cast<unsigned int>(O_NONBLOCK);
  auto flags = ::fcntl(stdout_pipe[0], F_GETFL, 0);
  if (flags >= 0) {
    ::fcntl(stdout_pipe[0], F_SETFL,
            static_cast<int>(static_cast<unsigned int>(flags) | nonblocking));
  }
  flags = ::fcntl(stderr_pipe[0], F_GETFL, 0);
  if (flags >= 0) {
    ::fcntl(stderr_pipe[0], F_SETFL,
            static_cast<int>(static_cast<unsigned int>(flags) | nonblocking));
  }
  const auto output_limit = static_cast<std::size_t>(spec.output_limit_bytes);
  auto stdout_capture = PipeCapture{.fd = stdout_pipe[0], .data = {}, .limit = output_limit, .exceeded = false};
  auto stderr_capture =
      PipeCapture{.fd = stderr_pipe[0], .data = {}, .limit = MAX_STDERR_CAPTURE_BYTES, .exceeded = false};
  const auto start = std::chrono::steady_clock::now();
  auto timed_out = false;
  auto exit_code = -1;
  while (true) {
    if (auto ticked = tick(); !ticked.has_value()) {
      ::kill(-child, SIGKILL);
      ::waitpid(child, nullptr, 0);
      return std::unexpected(ticked.error());
    }
    auto poll_fds = std::array<struct pollfd, 2>{{
        {.fd = stdout_capture.fd, .events = POLLIN, .revents = 0},
        {.fd = stderr_capture.fd, .events = POLLIN, .revents = 0},
    }};
    const auto ready = ::poll(poll_fds.data(), poll_fds.size(), static_cast<int>(POLL_INTERVAL_MS));
    if (ready > 0) {
      read_available(stdout_capture);
      read_available(stderr_capture);
    }
    auto status = 0;
    const auto waited = ::waitpid(child, &status, WNOHANG);
    if (waited == child) {
      if (WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
      } else if (WIFSIGNALED(status)) {
        exit_code = -WTERMSIG(status);
      }
      break;
    }
    if (current_steady_ms(start) > spec.time_limit_ms + WALL_CLOCK_GRACE_MS) {
      timed_out = true;
      ::kill(-child, SIGKILL);
      ::waitpid(child, &status, 0);
      break;
    }
  }
  read_available(stdout_capture);
  read_available(stderr_capture);
  if (stdout_capture.fd >= 0) {
    ::close(stdout_capture.fd);
  }
  if (stderr_capture.fd >= 0) {
    ::close(stderr_capture.fd);
  }
  auto outcome = ProcessOutcome{
      .exit_code = exit_code,
      .timed_out = timed_out,
      .oom_killed = false,
      .output_limit_exceeded = stdout_capture.exceeded,
      .stdout_text = std::move(stdout_capture.data),
      .stderr_text = std::move(stderr_capture.data),
      .cgroup_events_summary = {},
      .time_ms = 0,
      .memory_kb = 0,
  };
  auto accounting = cgroup->read_accounting();
  if (accounting.has_value()) {
    outcome.time_ms = static_cast<std::int32_t>(accounting->cpu.usage_usec / 1000ULL);
    outcome.memory_kb = static_cast<std::int32_t>(accounting->memory_peak_bytes / 1024ULL);
    outcome.cgroup_events_summary = summarize_memory_events(accounting->memory_events);
    const auto oom = accounting->memory_events.counts.find("oom_kill");
    outcome.oom_killed = oom != accounting->memory_events.counts.end() && oom->second > 0;
  }
  auto cgroup_removed = cgroup->remove();
  (void)cgroup_removed;
  auto cleanup_error = std::error_code{};
  std::filesystem::remove(config_path, cleanup_error);
  return outcome;
}

auto load_worker_config(const std::string& scratch_root, const std::string& deploy_dir,
                        std::int64_t ack_wait_ns) -> Result<WorkerConfig> {
  if (!is_safe_absolute_path(scratch_root)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "scratch_root must be an absolute path"));
  }
  if (!is_safe_absolute_path(deploy_dir)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "deploy_dir must be an absolute path"));
  }
  auto heartbeat = make_heartbeat_plan(ack_wait_ns);
  if (!heartbeat.has_value()) {
    return std::unexpected(heartbeat.error());
  }
  auto manifest = load_polyglot_manifest(std::filesystem::path{deploy_dir} / "languages.json");
  if (!manifest.has_value()) {
    return std::unexpected(manifest.error());
  }
  auto bundle = validate_manifest_bundle(*manifest, std::filesystem::path{deploy_dir});
  if (!bundle.has_value()) {
    return std::unexpected(bundle.error());
  }
  return WorkerConfig{
      .ack_wait_ns = ack_wait_ns,
      .scratch_root = scratch_root,
      .deploy_dir = deploy_dir,
      .manifest = std::move(*manifest),
  };
}

auto ensure_scratch_root_access(const std::string& scratch_root) -> Result<void> {
  if (!is_safe_absolute_path(scratch_root)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "scratch_root must be an absolute path"));
  }
  auto error = std::error_code{};
  if (!std::filesystem::is_directory(scratch_root, error) || error) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "scratch_root is not a directory: " + scratch_root));
  }
  constexpr auto DIR_PERMS = std::filesystem::perms::owner_all |
                             std::filesystem::perms::group_read |
                             std::filesystem::perms::group_exec |
                             std::filesystem::perms::others_read |
                             std::filesystem::perms::others_exec;
  std::filesystem::permissions(scratch_root, DIR_PERMS, std::filesystem::perm_options::replace,
                               error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "cannot make scratch_root traversable: " + error.message()));
  }
  return {};
}

JudgeWorker::JudgeWorker(WorkerConfig config, MessageStream& stream, BundleReader& bundles,
                         SandboxExecutor& executor, EventPublisher& publisher)
    : config_(std::move(config)),
      stream_(&stream),
      bundles_(&bundles),
      executor_(&executor),
      publisher_(&publisher) {}

auto JudgeWorker::poll_once() -> Result<std::optional<WorkerRunSummary>> {
  auto message = stream_->next_message();
  if (!message.has_value()) {
    return std::unexpected(message.error());
  }
  if (!message->has_value()) {
    return std::optional<WorkerRunSummary>{};
  }
  auto summary = process_message(**message);
  if (!summary.has_value()) {
    return std::unexpected(summary.error());
  }
  return summary;
}

auto JudgeWorker::process_message(const StreamMessage& message) -> Result<WorkerRunSummary> {
  auto kind = wire::parse_judge_job_subject(message.subject);
  if (!kind.has_value()) {
    return std::unexpected(kind.error());
  }
  auto job = wire::decode_judge_job(message.payload);
  if (!job.has_value()) {
    return std::unexpected(job.error());
  }
  if (job->job_kind != *kind || job->job_kind == wire::JudgeJobKind::unspecified) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "judge job subject and payload kind disagree"));
  }
  if (auto valid = validate_worker_job_id(job->job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto scratch_path = scratch_directory_for(config_, job->job_id);
  if (!scratch_path.has_value()) {
    return std::unexpected(scratch_path.error());
  }
  auto plan = make_heartbeat_plan(config_.ack_wait_ns);
  if (!plan.has_value()) {
    return std::unexpected(plan.error());
  }
  auto heartbeat = InProgressHeartbeat{
      *plan,
      [this, &message]() { return stream_->extend_progress(message.ack_token); },
      []() { return std::chrono::steady_clock::now(); }};
  const auto tick = [&heartbeat]() -> Result<void> {
    auto result = heartbeat.tick();
    if (!result.has_value()) {
      return std::unexpected(result.error());
    }
    return {};
  };
  auto summary = WorkerRunSummary{.job_id = job->job_id};
  auto sequence = std::int64_t{0};
  const auto emit = [&](wire::JudgeEvent event) -> Result<void> {
    event.event_seq = ++sequence;
    event.occurred_at_epoch_ms = now_epoch_ms();
    auto published = publish_judge_event(*publisher_, *job, std::move(event));
    if (!published.has_value()) {
      return std::unexpected(published.error());
    }
    ++summary.events_published;
    return {};
  };
  const auto acknowledge = [&]() -> Result<void> {
    auto acked = stream_->acknowledge(message.ack_token);
    if (!acked.has_value()) {
      return std::unexpected(acked.error());
    }
    summary.acknowledged = true;
    return {};
  };
  const auto fail_system = [&](std::string_view reason) -> Result<WorkerRunSummary> {
    auto event = wire::JudgeEvent{};
    event.event_kind = wire::JudgeEventKind::system_failed;
    event.verdict = wire::Verdict::system_failed;
    event.message = std::string{reason};
    auto published = emit(std::move(event));
    if (!published.has_value()) {
      return std::unexpected(published.error());
    }
    auto acked = acknowledge();
    if (!acked.has_value()) {
      return std::unexpected(acked.error());
    }
    summary.system_failed = true;
    return summary;
  };
  const auto retry_or_fail = [&](const Error& err) -> Result<WorkerRunSummary> {
    if (err.code == ErrorCode::unavailable && message.delivery_count < config_.max_deliver) {
      const auto shift = static_cast<unsigned>(
          std::clamp<std::int32_t>(message.delivery_count - 1, 0, 4));
      const auto base =
          config_.retry_delay_ms > 0 ? config_.retry_delay_ms : DEFAULT_RETRY_DELAY_MS;
      const auto multiplier = static_cast<std::int64_t>(1ULL << shift);
      const auto delay_ms = std::min<std::int64_t>(base * multiplier, MAX_RETRY_DELAY_MS);
      auto nacked = stream_->negative_acknowledge(message.ack_token, delay_ms);
      if (!nacked.has_value()) {
        return std::unexpected(nacked.error());
      }
      summary.retried = true;
      summary.retry_delay_ms = delay_ms;
      return summary;
    }
    return fail_system(err.message);
  };

  auto profile = find_profile(config_.manifest, job->language);
  if (!profile.has_value()) {
    return fail_system(profile.error().message);
  }
  const auto scratch = *scratch_path;
  {
    auto error = std::error_code{};
    std::filesystem::remove_all(scratch, error);
    error.clear();
    for (const auto* child : {"", "student", "checker", "interactor"}) {
      const auto directory = child[0] == '\0' ? scratch : scratch / child;
      std::filesystem::create_directories(directory, error);
      if (error) {
        return retry_or_fail(Error::make(ErrorCode::unavailable,
                                         "cannot prepare scratch directory: " + error.message()));
      }
      std::filesystem::permissions(directory,
                                   std::filesystem::perms::owner_all |
                                       std::filesystem::perms::group_read |
                                       std::filesystem::perms::group_exec,
                                   std::filesystem::perm_options::replace, error);
      error.clear();
    }
    if (auto owned = set_scratch_owner_tree(scratch, config_.outside_uid, config_.outside_gid);
        !owned.has_value()) {
      return fail_system(owned.error().message);
    }
  }
  if (job->source_ref.bucket.empty() || job->source_ref.key.empty()) {
    return fail_system("job source_ref is missing");
  }
  auto source = read_verified_bundle(*bundles_, job->source_ref, MAX_SOURCE_BUNDLE_BYTES);
  if (!source.has_value()) {
    return retry_or_fail(source.error());
  }
  const auto task_directory = scratch / "task";
  if (!job->task_archive_ref.key.empty()) {
    auto archive = read_verified_bundle(*bundles_, job->task_archive_ref,
                                        static_cast<std::size_t>(MAX_ARCHIVE_BUNDLE_BYTES));
    if (!archive.has_value()) {
      return retry_or_fail(archive.error());
    }
    const auto archive_bytes =
        std::span<const std::byte>{reinterpret_cast<const std::byte*>(archive->data()),
                                   archive->size()};
    auto extracted = extract_bundle(archive_bytes,
                                    static_cast<std::size_t>(job->task_archive_ref.size_bytes),
                                    task_directory);
    if (!extracted.has_value()) {
      return retry_or_fail(extracted.error());
    }
    for (const auto& name : {WORKER_BUNDLE_CHECKER_FILE, WORKER_BUNDLE_INTERACTOR_FILE}) {
      const auto path = task_directory / std::string{name};
      if (std::filesystem::is_regular_file(path)) {
        auto error = std::error_code{};
        std::filesystem::permissions(path,
                                     std::filesystem::perms::owner_all |
                                         std::filesystem::perms::group_read |
                                         std::filesystem::perms::group_exec,
                                     std::filesystem::perm_options::replace, error);
      }
    }
  } else {
    auto error = std::error_code{};
    std::filesystem::create_directories(task_directory, error);
  }
  if (auto owned = set_scratch_owner_tree(task_directory, config_.outside_uid, config_.outside_gid);
      !owned.has_value()) {
    return fail_system(owned.error().message);
  }
  if (!std::filesystem::is_regular_file(task_directory / std::string{WORKER_BUNDLE_INPUT_FILE}) ||
      !std::filesystem::is_regular_file(task_directory / std::string{WORKER_BUNDLE_ANSWER_FILE})) {
    return fail_system("task bundle must contain input.txt and answer.txt");
  }
  if (job->task_kind == wire::TaskKind::interactive) {
    return fail_system("interactive two-pipe execution is not available in this worker adapter");
  }
  const auto is_output_only = job->task_kind == wire::TaskKind::output_only;
  const auto student_source = scratch / "student" / (*profile)->source_filename;
  const auto student_output = scratch / "student" / "output.txt";
  if (is_output_only) {
    auto written =
        write_scratch_file(student_output, *source, config_.outside_uid, config_.outside_gid);
    if (!written.has_value()) {
      return retry_or_fail(written.error());
    }
  } else {
    auto written =
        write_scratch_file(student_source, *source, config_.outside_uid, config_.outside_gid);
    if (!written.has_value()) {
      return retry_or_fail(written.error());
    }
  }
  const auto request = JobPlanRequest{
      .scratch_dir = scratch.string(),
      .tools_dir = task_directory.string(),
      .input_file = (task_directory / std::string{WORKER_BUNDLE_INPUT_FILE}).string(),
      .answer_file = (task_directory / std::string{WORKER_BUNDLE_ANSWER_FILE}).string(),
      .submitted_output = student_output.string(),
  };
  auto job_plan = plan_job(*job, config_.manifest, std::filesystem::path{config_.deploy_dir},
                           request);
  if (!job_plan.has_value()) {
    return retry_or_fail(job_plan.error());
  }
  if (job_plan->run.has_value() && job_plan->execution.stdin_source == "input_file") {
    job_plan->run->stdin_file = request.input_file;
  }
  auto compiler_output = std::string{};
  if (job_plan->compile.has_value()) {
    auto compiling = wire::JudgeEvent{};
    compiling.event_kind = wire::JudgeEventKind::compiling;
    auto published = emit(std::move(compiling));
    if (!published.has_value()) {
      return std::unexpected(published.error());
    }
    auto compiled = executor_->execute(*job_plan->compile, tick);
    if (!compiled.has_value()) {
      return retry_or_fail(compiled.error());
    }
    compiler_output = compiled->stdout_text;
    if (!compiled->stderr_text.empty()) {
      if (!compiler_output.empty()) {
        compiler_output.push_back('\n');
      }
      compiler_output += compiled->stderr_text;
    }
    compiler_output = wire::truncate_utf8(compiler_output, wire::MAX_COMPILER_OUTPUT_BYTES);
    auto compiled_event = wire::JudgeEvent{};
    compiled_event.event_kind = wire::JudgeEventKind::compiled;
    compiled_event.compiler_output = compiler_output;
    compiled_event.sandbox_profile_version = job_plan->sandbox_profile_version;
    published = emit(std::move(compiled_event));
    if (!published.has_value()) {
      return std::unexpected(published.error());
    }
    if (compiled->timed_out || compiled->exit_code != 0) {
      auto finished = wire::JudgeEvent{};
      finished.event_kind = wire::JudgeEventKind::run_finished;
      finished.verdict = wire::Verdict::compilation_error;
      finished.compiler_output = compiler_output;
      finished.sandbox_profile_version = job_plan->sandbox_profile_version;
      finished.time_ms = compiled->time_ms;
      finished.memory_kb = compiled->memory_kb;
      finished.cgroup_events_summary = compiled->cgroup_events_summary;
      finished.message = compiled->timed_out ? "compilation timed out" : "compilation failed";
      published = emit(std::move(finished));
      if (!published.has_value()) {
        return std::unexpected(published.error());
      }
      auto acked = acknowledge();
      if (!acked.has_value()) {
        return std::unexpected(acked.error());
      }
      return summary;
    }
    if (!(*profile)->binary_name.empty()) {
      const auto binary = scratch / "student" / (*profile)->binary_name;
      auto error = std::error_code{};
      if (!std::filesystem::is_regular_file(binary, error)) {
        return fail_system("compilation produced no binary");
      }
      const auto binary_size = std::filesystem::file_size(binary, error);
      if (error || binary_size > static_cast<std::uintmax_t>(job->max_binary_bytes)) {
        return fail_system("binary exceeds max_binary_bytes");
      }
    }
  }
  const auto max_score = read_score_file(task_directory / std::string{WORKER_BUNDLE_SCORE_FILE});
  auto run_verdict = wire::Verdict::ok;
  auto run_message = std::string{};
  auto run_time_ms = 0;
  auto run_memory_kb = 0;
  auto run_events = std::string{};
  if (job_plan->run.has_value()) {
    auto executed = executor_->execute(*job_plan->run, tick);
    if (!executed.has_value()) {
      return retry_or_fail(executed.error());
    }
    run_time_ms = executed->time_ms;
    run_memory_kb = executed->memory_kb;
    run_events = executed->cgroup_events_summary;
    if (executed->timed_out) {
      run_verdict = wire::Verdict::time_limit_exceeded;
      run_message = "time limit exceeded";
    } else if (executed->oom_killed) {
      run_verdict = wire::Verdict::memory_limit_exceeded;
      run_message = "memory limit exceeded";
    } else if (executed->output_limit_exceeded) {
      run_verdict = wire::Verdict::output_limit_exceeded;
      run_message = "output limit exceeded";
    } else if (executed->exit_code != 0) {
      run_verdict = wire::Verdict::runtime_error;
      run_message = wire::truncate_utf8(executed->stderr_text, wire::MAX_EVENT_MESSAGE_BYTES);
    }
    auto written = write_scratch_file(student_output, executed->stdout_text,
                                      config_.outside_uid, config_.outside_gid);
    if (!written.has_value()) {
      return retry_or_fail(written.error());
    }
  }
  auto test_verdict = run_verdict;
  auto test_message = run_message;
  auto checker_time_ms = 0;
  auto checker_memory_kb = 0;
  auto checker_events = std::string{};
  if (test_verdict == wire::Verdict::ok && job_plan->checker.has_value()) {
    auto checked = executor_->execute(*job_plan->checker, tick);
    if (!checked.has_value()) {
      return retry_or_fail(checked.error());
    }
    checker_time_ms = checked->time_ms;
    checker_memory_kb = checked->memory_kb;
    checker_events = checked->cgroup_events_summary;
    if (checked->timed_out || checked->oom_killed) {
      test_verdict = wire::Verdict::system_failed;
      test_message = checked->timed_out ? "checker timed out" : "checker ran out of memory";
    } else {
      test_verdict = map_checker_exit_code(checked->exit_code);
      auto diagnostic = checked->stderr_text;
      if (diagnostic.empty()) {
        diagnostic = checked->stdout_text;
      }
      test_message = wire::truncate_utf8(diagnostic, wire::MAX_EVENT_MESSAGE_BYTES);
    }
  }
  const auto score_fraction = test_verdict == wire::Verdict::ok ? 1.0 : 0.0;
  const auto earned = test_verdict == wire::Verdict::ok ? static_cast<double>(max_score) : 0.0;
  auto test_event = wire::JudgeEvent{};
  test_event.event_kind = wire::JudgeEventKind::test_finished;
  test_event.subtask_position = 0;
  test_event.test_ordinal = 1;
  test_event.verdict = test_verdict;
  test_event.time_ms = run_time_ms + checker_time_ms;
  test_event.memory_kb = std::max(run_memory_kb, checker_memory_kb);
  test_event.score_fraction = score_fraction;
  test_event.message = test_message;
  test_event.sandbox_profile_version = job_plan->sandbox_profile_version;
  test_event.cgroup_events_summary = run_events.empty() ? checker_events : run_events;
  auto published = emit(std::move(test_event));
  if (!published.has_value()) {
    return std::unexpected(published.error());
  }
  auto subtask_event = wire::JudgeEvent{};
  subtask_event.event_kind = wire::JudgeEventKind::subtask_finished;
  subtask_event.subtask_position = 0;
  subtask_event.verdict = test_verdict;
  subtask_event.total_score = earned;
  subtask_event.max_score = static_cast<double>(max_score);
  subtask_event.score_fraction = score_fraction;
  subtask_event.short_circuited = false;
  subtask_event.message = test_message;
  published = emit(std::move(subtask_event));
  if (!published.has_value()) {
    return std::unexpected(published.error());
  }
  auto finished = wire::JudgeEvent{};
  finished.event_kind = wire::JudgeEventKind::run_finished;
  finished.verdict = test_verdict;
  finished.total_score = earned;
  finished.max_score = static_cast<double>(max_score);
  finished.time_ms = run_time_ms + checker_time_ms;
  finished.memory_kb = std::max(run_memory_kb, checker_memory_kb);
  finished.compiler_output = compiler_output;
  finished.sandbox_profile_version = job_plan->sandbox_profile_version;
  finished.cgroup_events_summary = run_events.empty() ? checker_events : run_events;
  finished.message = test_message;
  published = emit(std::move(finished));
  if (!published.has_value()) {
    return std::unexpected(published.error());
  }
  auto acked = acknowledge();
  if (!acked.has_value()) {
    return std::unexpected(acked.error());
  }
  return summary;
}

}  // namespace cms::judge::nsjail
