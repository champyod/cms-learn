#include <cms/judge/handoff.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/judge/archive.hpp>
#include <cms/judge/heartbeat.hpp>

namespace cms::judge::runtime {
namespace {

constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
constexpr std::size_t MAX_META_BYTES = 16U * 1024U;
constexpr std::size_t MAX_EVENTS_FILE_BYTES = 16U * 1024U * 1024U;
constexpr std::string_view SOURCE_FILE = "source.bin";
constexpr std::string_view TASK_FILE = "task.tar";
constexpr std::string_view JOB_FILE = "job.pb";
constexpr std::string_view META_FILE = "meta.txt";

auto sha256_hex(std::string_view text) -> std::string {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(),
                     text.empty() ? nullptr : reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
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

auto bytes_to_hex(std::span<const std::byte> bytes) -> std::string {
  auto out = std::string{};
  out.reserve(bytes.size() * 2U);
  for (const auto byte : bytes) {
    const auto value = std::to_integer<unsigned int>(byte);
    out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[value & 0x0FU]);
  }
  return out;
}

auto string_to_hex(std::string_view text) -> std::string {
  return bytes_to_hex(
      std::span<const std::byte>{reinterpret_cast<const std::byte*>(text.data()), text.size()});
}

auto hex_to_bytes(std::string_view hex) -> Result<std::vector<std::byte>> {
  if (hex.size() % 2U != 0U) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "handoff hex string has odd length"));
  }
  auto out = std::vector<std::byte>{};
  out.reserve(hex.size() / 2U);
  const auto nibble = [](char ch) -> int {
    if (ch >= '0' && ch <= '9') {
      return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
      return 10 + (ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
      return 10 + (ch - 'A');
    }
    return -1;
  };
  for (std::size_t index = 0; index < hex.size(); index += 2U) {
    const auto high = nibble(hex[index]);
    const auto low = nibble(hex[index + 1U]);
    if (high < 0 || low < 0) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "handoff hex string is malformed"));
    }
    out.push_back(static_cast<std::byte>((static_cast<unsigned int>(high) << 4U) |
                                         static_cast<unsigned int>(low)));
  }
  return out;
}

auto hex_to_string(std::string_view hex) -> Result<std::string> {
  auto bytes = hex_to_bytes(hex);
  if (!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  return std::string{reinterpret_cast<const char*>(bytes->data()), bytes->size()};
}

auto parse_i64(std::string_view text) -> Result<std::int64_t> {
  auto value = std::int64_t{0};
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "handoff integer field is malformed"));
  }
  return value;
}

auto write_bytes(const std::filesystem::path& path, std::span<const std::byte> data)
    -> Result<void> {
  auto error = std::error_code{};
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot create handoff parent directory: " + error.message()));
  }
  auto stream = std::ofstream{path, std::ios::binary | std::ios::trunc};
  if (!stream) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot open handoff file for writing: " + path.string()));
  }
  if (!data.empty()) {
    stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  }
  stream.flush();
  if (!stream) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot write handoff file: " + path.string()));
  }
  stream.close();
  constexpr auto FILE_PERMS = std::filesystem::perms::owner_read |
                              std::filesystem::perms::owner_write |
                              std::filesystem::perms::group_read |
                              std::filesystem::perms::group_write |
                              std::filesystem::perms::others_read;
  std::filesystem::permissions(path, FILE_PERMS, std::filesystem::perm_options::replace, error);
  return {};
}

auto write_text(const std::filesystem::path& path, std::string_view text) -> Result<void> {
  return write_bytes(
      path,
      std::span<const std::byte>{reinterpret_cast<const std::byte*>(text.data()), text.size()});
}

auto write_text_atomic(const std::filesystem::path& target, std::string_view text) -> Result<void> {
  const auto temp = std::filesystem::path{target.string() + ".tmp"};
  if (auto written = write_text(temp, text); !written.has_value()) {
    return written;
  }
  auto error = std::error_code{};
  std::filesystem::rename(temp, target, error);
  if (error) {
    auto cleanup = std::error_code{};
    std::filesystem::remove(temp, cleanup);
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot rename handoff file: " + error.message()));
  }
  return {};
}

auto read_bytes(const std::filesystem::path& path, std::size_t max_bytes)
    -> Result<std::vector<std::byte>> {
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "handoff file not found: " + path.string()));
  }
  auto out = std::vector<std::byte>{};
  auto buffer = std::array<char, 8192>{};
  while (stream) {
    stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = stream.gcount();
    if (count > 0) {
      const auto size = static_cast<std::size_t>(count);
      if (size > max_bytes || out.size() > max_bytes - size) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "handoff file exceeds size bound"));
      }
      const auto old_size = out.size();
      out.resize(old_size + size);
      std::copy_n(reinterpret_cast<const std::byte*>(buffer.data()), size, out.data() + old_size);
    }
  }
  return out;
}

auto read_text(const std::filesystem::path& path, std::size_t max_bytes) -> Result<std::string> {
  auto bytes = read_bytes(path, max_bytes);
  if (!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  return std::string{reinterpret_cast<const char*>(bytes->data()), bytes->size()};
}

auto split_tabs(std::string_view line) -> std::vector<std::string_view> {
  auto parts = std::vector<std::string_view>{};
  std::size_t start = 0;
  while (true) {
    const auto pos = line.find('\t', start);
    if (pos == std::string_view::npos) {
      parts.push_back(line.substr(start));
      break;
    }
    parts.push_back(line.substr(start, pos - start));
    start = pos + 1;
  }
  return parts;
}

auto now_epoch_ms() -> std::int64_t {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

auto read_verified_broker_bundle(nsjail::BundleReader& reader, const wire::ObjectRef& ref,
                                 std::size_t max_bytes) -> Result<std::string> {
  if (ref.bucket.empty() || ref.key.empty() || !is_sha256_hex(ref.sha256_hex) ||
      ref.size_bytes < 0 || static_cast<std::uint64_t>(ref.size_bytes) > max_bytes) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "bundle ObjectRef is malformed"));
  }
  auto bytes = reader.read_bundle(ref);
  if (!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  if (static_cast<std::uint64_t>(bytes->size()) != static_cast<std::uint64_t>(ref.size_bytes)) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "bundle size does not match its ObjectRef"));
  }
  if (sha256_hex(*bytes) != ref.sha256_hex) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "bundle SHA-256 does not match its ObjectRef"));
  }
  return bytes;
}

auto compute_retry_delay_ms(std::int32_t delivery_count, std::int64_t base_delay_ms) -> std::int64_t {
  const auto shift = static_cast<unsigned>(std::clamp<std::int32_t>(delivery_count - 1, 0, 4));
  const auto base = base_delay_ms > 0 ? base_delay_ms : nsjail::DEFAULT_RETRY_DELAY_MS;
  const auto multiplier = static_cast<std::int64_t>(1ULL << shift);
  return std::min<std::int64_t>(base * multiplier, nsjail::MAX_RETRY_DELAY_MS);
}

class HandoffBundleReader final : public nsjail::BundleReader {
 public:
  HandoffBundleReader(std::filesystem::path job_dir, wire::ObjectRef source_ref,
                      wire::ObjectRef task_ref)
      : job_dir_(std::move(job_dir)),
        source_ref_(std::move(source_ref)),
        task_ref_(std::move(task_ref)) {}

  auto read_bundle(const wire::ObjectRef& ref) -> Result<std::string> override {
    if (ref.bucket == source_ref_.bucket && ref.key == source_ref_.key) {
      return read_text(job_dir_ / std::string{SOURCE_FILE}, nsjail::MAX_SOURCE_BUNDLE_BYTES);
    }
    if (!task_ref_.key.empty() && ref.bucket == task_ref_.bucket && ref.key == task_ref_.key) {
      return read_text(job_dir_ / std::string{TASK_FILE},
                       static_cast<std::size_t>(nsjail::MAX_ARCHIVE_BUNDLE_BYTES));
    }
    return std::unexpected(
        Error::make(ErrorCode::not_found, "handoff bundle does not match staged job refs"));
  }

 private:
  std::filesystem::path job_dir_;
  wire::ObjectRef source_ref_;
  wire::ObjectRef task_ref_;
};

class HandoffEventPublisher final : public nsjail::EventPublisher {
 public:
  auto publish(const nsjail::PublishedEvent& event) -> Result<void> override {
    events_.push_back(event);
    return {};
  }

  [[nodiscard]] auto events() const noexcept -> const std::vector<nsjail::PublishedEvent>& {
    return events_;
  }

 private:
  std::vector<nsjail::PublishedEvent> events_;
};

class HandoffMessageStream final : public nsjail::MessageStream {
 public:
  auto next_message() -> Result<std::optional<nsjail::StreamMessage>> override {
    return std::optional<nsjail::StreamMessage>{};
  }

  auto acknowledge(std::string_view ack_token) -> Result<void> override {
    (void)ack_token;
    status_ = HandoffStatus::ack;
    return {};
  }

  auto extend_progress(std::string_view ack_token) -> Result<void> override {
    (void)ack_token;
    return {};
  }

  auto negative_acknowledge(std::string_view ack_token, std::int64_t delay_ms)
      -> Result<void> override {
    (void)ack_token;
    status_ = HandoffStatus::nak;
    retry_delay_ms_ = delay_ms;
    return {};
  }

  [[nodiscard]] auto status() const noexcept -> HandoffStatus { return status_; }
  [[nodiscard]] auto retry_delay_ms() const noexcept -> std::int64_t { return retry_delay_ms_; }

 private:
  HandoffStatus status_{HandoffStatus::fail};
  std::int64_t retry_delay_ms_{0};
};

}  // namespace

auto ensure_handoff_directories(const std::filesystem::path& handoff_dir) -> Result<HandoffLayout> {
  if (handoff_dir.empty() || !handoff_dir.is_absolute()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "handoff_dir must be an absolute path"));
  }
  auto layout = HandoffLayout{
      .root = handoff_dir,
      .staging = handoff_dir / "staging",
      .inbox = handoff_dir / "inbox",
      .processing = handoff_dir / "processing",
      .outbox = handoff_dir / "outbox",
  };
  constexpr auto DIR_PERMS = std::filesystem::perms::owner_all | std::filesystem::perms::group_all |
                             std::filesystem::perms::others_all;
  auto error = std::error_code{};
  for (const auto* path :
       {&layout.root, &layout.staging, &layout.inbox, &layout.processing, &layout.outbox}) {
    std::filesystem::create_directories(*path, error);
    if (error) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "cannot create handoff directory " + path->string() +
                                             ": " + error.message()));
    }
    std::filesystem::permissions(*path, DIR_PERMS, std::filesystem::perm_options::replace, error);
    error.clear();
  }
  return layout;
}

auto encode_handoff_event(const nsjail::PublishedEvent& event) -> std::string {
  auto line = event.subject;
  line.push_back('\t');
  line += bytes_to_hex(event.payload);
  line.push_back('\t');
  line += std::to_string(event.headers.size());
  for (const auto& [key, value] : event.headers) {
    line.push_back('\t');
    line += string_to_hex(key);
    line.push_back('=');
    line += string_to_hex(value);
  }
  return line;
}

auto decode_handoff_event(std::string_view line) -> Result<nsjail::PublishedEvent> {
  const auto parts = split_tabs(line);
  if (parts.size() < 3) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "handoff event line has fewer than 3 fields"));
  }
  auto payload = hex_to_bytes(parts[1]);
  if (!payload.has_value()) {
    return std::unexpected(payload.error());
  }
  auto header_count = parse_i64(parts[2]);
  if (!header_count.has_value() || *header_count < 0 ||
      static_cast<std::size_t>(*header_count) != parts.size() - 3U) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "handoff event header count mismatch"));
  }
  auto event = nsjail::PublishedEvent{
      .subject = std::string{parts[0]},
      .headers = {},
      .payload = std::move(*payload),
  };
  event.headers.reserve(static_cast<std::size_t>(*header_count));
  for (std::size_t index = 3; index < parts.size(); ++index) {
    const auto eq = parts[index].find('=');
    if (eq == std::string_view::npos) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "handoff event header entry missing '='"));
    }
    auto key = hex_to_string(parts[index].substr(0, eq));
    auto value = hex_to_string(parts[index].substr(eq + 1));
    if (!key.has_value() || !value.has_value()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "handoff event header entry is malformed"));
    }
    event.headers.emplace_back(std::move(*key), std::move(*value));
  }
  return event;
}

auto stage_handoff_job(const HandoffLayout& layout, const nsjail::StreamMessage& message,
                       const wire::JudgeJob& job, std::string_view source_bytes,
                       std::string_view task_archive_bytes) -> Result<void> {
  if (auto valid = wire::validate_job_id(job.job_id); !valid.has_value()) {
    return valid;
  }
  cleanup_handoff_job(layout, job.job_id);
  const auto staging_dir = layout.staging / job.job_id;
  const auto inbox_dir = layout.inbox / job.job_id;
  auto error = std::error_code{};
  std::filesystem::create_directories(staging_dir, error);
  if (error) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot create staging directory: " + error.message()));
  }
  constexpr auto DIR_PERMS = std::filesystem::perms::owner_all | std::filesystem::perms::group_all |
                             std::filesystem::perms::others_all;
  std::filesystem::permissions(staging_dir, DIR_PERMS, std::filesystem::perm_options::replace, error);
  error.clear();
  if (auto wrote = write_bytes(staging_dir / std::string{JOB_FILE}, message.payload);
      !wrote.has_value()) {
    cleanup_handoff_job(layout, job.job_id);
    return wrote;
  }
  if (auto wrote = write_text(staging_dir / std::string{SOURCE_FILE}, source_bytes);
      !wrote.has_value()) {
    cleanup_handoff_job(layout, job.job_id);
    return wrote;
  }
  if (!job.task_archive_ref.key.empty()) {
    if (auto wrote = write_text(staging_dir / std::string{TASK_FILE}, task_archive_bytes);
        !wrote.has_value()) {
      cleanup_handoff_job(layout, job.job_id);
      return wrote;
    }
  }
  const auto meta = message.subject + "\t" + std::to_string(message.delivery_count) + "\n";
  if (auto wrote = write_text(staging_dir / std::string{META_FILE}, meta); !wrote.has_value()) {
    cleanup_handoff_job(layout, job.job_id);
    return wrote;
  }
  std::filesystem::rename(staging_dir, inbox_dir, error);
  if (error) {
    cleanup_handoff_job(layout, job.job_id);
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot publish job to handoff inbox: " + error.message()));
  }
  return {};
}

auto claim_next_handoff_job(const HandoffLayout& layout) -> Result<std::optional<std::string>> {
  auto error = std::error_code{};
  if (!std::filesystem::is_directory(layout.inbox, error)) {
    return std::optional<std::string>{};
  }
  for (const auto& entry : std::filesystem::directory_iterator(layout.inbox, error)) {
    if (error) {
      break;
    }
    if (!entry.is_directory(error)) {
      error.clear();
      continue;
    }
    const auto name = entry.path().filename().string();
    if (auto valid = wire::validate_job_id(name); !valid.has_value()) {
      continue;
    }
    const auto target = layout.processing / name;
    auto rename_error = std::error_code{};
    std::filesystem::rename(entry.path(), target, rename_error);
    if (!rename_error) {
      return std::optional<std::string>{name};
    }
  }
  return std::optional<std::string>{};
}

auto process_claimed_handoff_job(const HandoffLayout& layout, std::string_view job_id,
                                 const nsjail::WorkerConfig& config,
                                 nsjail::SandboxExecutor& executor)
    -> Result<nsjail::WorkerRunSummary> {
  if (auto valid = wire::validate_job_id(job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  const auto id = std::string{job_id};
  const auto job_dir = layout.processing / id;
  const auto events_path = layout.outbox / (id + ".events");
  const auto done_path = layout.outbox / (id + ".done");

  const auto write_done = [&](std::string_view text) -> Result<void> {
    return write_text_atomic(done_path, text);
  };
  const auto remove_processing = [&]() {
    auto cleanup = std::error_code{};
    std::filesystem::remove_all(job_dir, cleanup);
  };

  auto meta_text = read_text(job_dir / std::string{META_FILE}, MAX_META_BYTES);
  auto payload = read_bytes(job_dir / std::string{JOB_FILE}, 4U * 1024U * 1024U);
  if (!meta_text.has_value() || !payload.has_value()) {
    (void)write_done("fail\thandoff_metadata_missing\n");
    remove_processing();
    return std::unexpected(meta_text.has_value() ? payload.error() : meta_text.error());
  }
  while (!meta_text->empty() && (meta_text->back() == '\n' || meta_text->back() == '\r')) {
    meta_text->pop_back();
  }
  const auto meta_parts = split_tabs(*meta_text);
  if (meta_parts.size() != 2) {
    (void)write_done("fail\thandoff_metadata_malformed\n");
    remove_processing();
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "handoff meta.txt is malformed"));
  }
  auto delivery = parse_i64(meta_parts[1]);
  if (!delivery.has_value() || *delivery < 1) {
    (void)write_done("fail\thandoff_delivery_count_invalid\n");
    remove_processing();
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "handoff delivery_count is invalid"));
  }
  auto job = wire::decode_judge_job(*payload);
  if (!job.has_value()) {
    (void)write_done("fail\t" + job.error().message + "\n");
    remove_processing();
    return std::unexpected(job.error());
  }
  auto stream = HandoffMessageStream{};
  auto bundles = HandoffBundleReader{job_dir, job->source_ref, job->task_archive_ref};
  auto publisher = HandoffEventPublisher{};
  auto worker = nsjail::JudgeWorker{config, stream, bundles, executor, publisher};
  auto summary = worker.process_message(nsjail::StreamMessage{
      .subject = std::string{meta_parts[0]},
      .payload = std::move(*payload),
      .ack_token = id,
      .delivery_count = static_cast<std::int32_t>(*delivery),
  });
  if (!summary.has_value()) {
    (void)write_done("fail\t" + summary.error().message + "\n");
    remove_processing();
    return std::unexpected(summary.error());
  }
  auto events_text = std::string{};
  for (const auto& event : publisher.events()) {
    events_text += encode_handoff_event(event);
    events_text.push_back('\n');
  }
  if (auto wrote = write_text_atomic(events_path, events_text); !wrote.has_value()) {
    (void)write_done("fail\t" + wrote.error().message + "\n");
    remove_processing();
    return std::unexpected(wrote.error());
  }
  if (summary->retried || stream.status() == HandoffStatus::nak) {
    if (auto wrote = write_done("nak\t" + std::to_string(summary->retry_delay_ms) + "\n");
        !wrote.has_value()) {
      remove_processing();
      return std::unexpected(wrote.error());
    }
  } else {
    if (auto wrote = write_done("ack\t0\n"); !wrote.has_value()) {
      remove_processing();
      return std::unexpected(wrote.error());
    }
  }
  remove_processing();
  return summary;
}

auto poll_handoff_result(const HandoffLayout& layout, std::string_view job_id)
    -> Result<std::optional<HandoffOutcome>> {
  if (auto valid = wire::validate_job_id(job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  const auto id = std::string{job_id};
  const auto done_path = layout.outbox / (id + ".done");
  auto error = std::error_code{};
  if (!std::filesystem::is_regular_file(done_path, error)) {
    return std::optional<HandoffOutcome>{};
  }
  auto done_text = read_text(done_path, MAX_META_BYTES);
  if (!done_text.has_value()) {
    return std::unexpected(done_text.error());
  }
  while (!done_text->empty() && (done_text->back() == '\n' || done_text->back() == '\r')) {
    done_text->pop_back();
  }
  const auto parts = split_tabs(*done_text);
  auto outcome = HandoffOutcome{};
  if (parts.empty()) {
    outcome.status = HandoffStatus::fail;
    outcome.message = "empty handoff done marker";
  } else if (parts[0] == "ack") {
    outcome.status = HandoffStatus::ack;
  } else if (parts[0] == "nak") {
    outcome.status = HandoffStatus::nak;
    if (parts.size() >= 2) {
      auto delay = parse_i64(parts[1]);
      outcome.retry_delay_ms = delay.has_value() ? *delay : nsjail::DEFAULT_RETRY_DELAY_MS;
    } else {
      outcome.retry_delay_ms = nsjail::DEFAULT_RETRY_DELAY_MS;
    }
  } else {
    outcome.status = HandoffStatus::fail;
    outcome.message = parts.size() >= 2 ? std::string{parts[1]} : std::string{"runner failed"};
  }
  const auto events_path = layout.outbox / (id + ".events");
  if (std::filesystem::is_regular_file(events_path, error)) {
    auto events_text = read_text(events_path, MAX_EVENTS_FILE_BYTES);
    if (!events_text.has_value()) {
      return std::unexpected(events_text.error());
    }
    std::size_t start = 0;
    while (start < events_text->size()) {
      const auto newline = events_text->find('\n', start);
      const auto end = newline == std::string::npos ? events_text->size() : newline;
      const auto line = std::string_view{*events_text}.substr(start, end - start);
      if (!line.empty()) {
        auto decoded = decode_handoff_event(line);
        if (!decoded.has_value()) {
          return std::unexpected(decoded.error());
        }
        outcome.events.push_back(std::move(*decoded));
      }
      if (newline == std::string::npos) {
        break;
      }
      start = newline + 1;
    }
  }
  return std::optional<HandoffOutcome>{std::move(outcome)};
}

void cleanup_handoff_job(const HandoffLayout& layout, std::string_view job_id) {
  if (auto valid = wire::validate_job_id(job_id); !valid.has_value()) {
    return;
  }
  const auto id = std::string{job_id};
  auto error = std::error_code{};
  std::filesystem::remove_all(layout.staging / id, error);
  std::filesystem::remove_all(layout.inbox / id, error);
  std::filesystem::remove_all(layout.processing / id, error);
  std::filesystem::remove(layout.outbox / (id + ".events"), error);
  std::filesystem::remove(layout.outbox / (id + ".events.tmp"), error);
  std::filesystem::remove(layout.outbox / (id + ".done"), error);
  std::filesystem::remove(layout.outbox / (id + ".done.tmp"), error);
}

auto run_broker_job(const HandoffLayout& layout, const nsjail::StreamMessage& message,
                    nsjail::MessageStream& stream, nsjail::BundleReader& bundles,
                    nsjail::EventPublisher& publisher, std::int64_t ack_wait_ns,
                    std::int32_t max_deliver, std::int64_t retry_delay_ms,
                    std::int64_t poll_interval_ms,
                    const std::function<bool()>& stop_requested)
    -> Result<nsjail::WorkerRunSummary> {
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
  if (auto valid = wire::validate_job_id(job->job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto summary = nsjail::WorkerRunSummary{.job_id = job->job_id};
  const auto fail_system = [&](std::string_view reason) -> Result<nsjail::WorkerRunSummary> {
    auto event = wire::JudgeEvent{};
    event.event_seq = 1;
    event.occurred_at_epoch_ms = now_epoch_ms();
    event.event_kind = wire::JudgeEventKind::system_failed;
    event.verdict = wire::Verdict::system_failed;
    event.message = std::string{reason};
    auto published = nsjail::publish_judge_event(publisher, *job, std::move(event));
    if (!published.has_value()) {
      return std::unexpected(published.error());
    }
    ++summary.events_published;
    auto acked = stream.acknowledge(message.ack_token);
    if (!acked.has_value()) {
      return std::unexpected(acked.error());
    }
    summary.acknowledged = true;
    summary.system_failed = true;
    return summary;
  };
  const auto retry_or_fail = [&](const Error& err) -> Result<nsjail::WorkerRunSummary> {
    if (err.code == ErrorCode::unavailable && message.delivery_count < max_deliver) {
      const auto delay_ms = compute_retry_delay_ms(message.delivery_count, retry_delay_ms);
      auto nacked = stream.negative_acknowledge(message.ack_token, delay_ms);
      if (!nacked.has_value()) {
        return std::unexpected(nacked.error());
      }
      summary.retried = true;
      summary.retry_delay_ms = delay_ms;
      return summary;
    }
    return fail_system(err.message);
  };

  if (job->source_ref.bucket.empty() || job->source_ref.key.empty()) {
    return fail_system("job source_ref is missing");
  }
  auto source = read_verified_broker_bundle(bundles, job->source_ref, nsjail::MAX_SOURCE_BUNDLE_BYTES);
  if (!source.has_value()) {
    return retry_or_fail(source.error());
  }
  auto archive_bytes = std::string{};
  if (!job->task_archive_ref.key.empty()) {
    auto archive = read_verified_broker_bundle(
        bundles, job->task_archive_ref, static_cast<std::size_t>(nsjail::MAX_ARCHIVE_BUNDLE_BYTES));
    if (!archive.has_value()) {
      return retry_or_fail(archive.error());
    }
    archive_bytes = std::move(*archive);
  }
  auto staged = stage_handoff_job(layout, message, *job, *source, archive_bytes);
  if (!staged.has_value()) {
    return retry_or_fail(staged.error());
  }
  auto plan = nsjail::make_heartbeat_plan(ack_wait_ns);
  if (!plan.has_value()) {
    cleanup_handoff_job(layout, job->job_id);
    return std::unexpected(plan.error());
  }
  auto heartbeat = nsjail::InProgressHeartbeat{
      *plan,
      [&stream, &message]() { return stream.extend_progress(message.ack_token); },
      []() { return std::chrono::steady_clock::now(); }};
  const auto sleep_ms = poll_interval_ms > 0 ? poll_interval_ms : 25;
  while (true) {
    if (auto ticked = heartbeat.tick(); !ticked.has_value()) {
      cleanup_handoff_job(layout, job->job_id);
      return std::unexpected(ticked.error());
    }
    auto result = poll_handoff_result(layout, job->job_id);
    if (!result.has_value()) {
      cleanup_handoff_job(layout, job->job_id);
      return retry_or_fail(result.error());
    }
    if (result->has_value()) {
      const auto& outcome = **result;
      for (const auto& event : outcome.events) {
        auto published = publisher.publish(event);
        if (!published.has_value()) {
          cleanup_handoff_job(layout, job->job_id);
          return std::unexpected(published.error());
        }
        ++summary.events_published;
      }
      if (outcome.status == HandoffStatus::nak) {
        auto nacked = stream.negative_acknowledge(message.ack_token, outcome.retry_delay_ms);
        cleanup_handoff_job(layout, job->job_id);
        if (!nacked.has_value()) {
          return std::unexpected(nacked.error());
        }
        summary.retried = true;
        summary.retry_delay_ms = outcome.retry_delay_ms;
        return summary;
      }
      if (outcome.status == HandoffStatus::fail) {
        auto failed = fail_system(outcome.message);
        cleanup_handoff_job(layout, job->job_id);
        return failed;
      }
      auto acked = stream.acknowledge(message.ack_token);
      cleanup_handoff_job(layout, job->job_id);
      if (!acked.has_value()) {
        return std::unexpected(acked.error());
      }
      summary.acknowledged = true;
      return summary;
    }
    if (stop_requested && stop_requested()) {
      // Atomically reclaim the job only if runner has not moved it to processing/.
      auto reclaim_error = std::error_code{};
      const auto reclaimed = layout.staging / job->job_id;
      std::filesystem::rename(layout.inbox / job->job_id, reclaimed, reclaim_error);
      if (!reclaim_error) {
        auto remove_error = std::error_code{};
        std::filesystem::remove_all(reclaimed, remove_error);
        auto nacked = stream.negative_acknowledge(message.ack_token, 0);
        if (!nacked.has_value()) {
          return std::unexpected(nacked.error());
        }
        summary.retried = true;
        return summary;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
  }
}

}  // namespace cms::judge::runtime
