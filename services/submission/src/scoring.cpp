#include <cms/submission/scoring.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::submission {
namespace {

auto is_space(char ch) noexcept -> bool {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

auto is_digit(char ch) noexcept -> bool {
  return ch >= '0' && ch <= '9';
}

auto is_finite_nonneg(double value) noexcept -> bool {
  return std::isfinite(value) && value >= 0.0;
}

class WeightsParser {
 public:
  explicit WeightsParser(std::string_view text) noexcept : text_(text) {}

  [[nodiscard]] auto parse() -> Result<std::map<std::int32_t, double>> {
    auto weights = std::map<std::int32_t, double>{};
    skip_space();
    if (at_end()) {
      return weights;
    }
    if (peek() != '{') {
      return fail("subtask_weights_json must be a JSON object");
    }
    ++pos_;
    skip_space();
    if (!at_end() && peek() == '}') {
      ++pos_;
      skip_space();
      return at_end() ? Result<std::map<std::int32_t, double>>{std::move(weights)}
                      : std::unexpected(Error::make(ErrorCode::invalid_argument,
                                                    "trailing data after subtask_weights_json"));
    }
    while (true) {
      auto key = parse_position();
      if (!key.has_value()) {
        return std::unexpected(key.error());
      }
      skip_space();
      if (at_end() || peek() != ':') {
        return fail("missing ':' after subtask position");
      }
      ++pos_;
      skip_space();
      auto value = parse_weight();
      if (!value.has_value()) {
        return std::unexpected(value.error());
      }
      if (weights.contains(*key)) {
        return fail("duplicate subtask position in subtask_weights_json");
      }
      weights.emplace(*key, *value);
      skip_space();
      if (at_end()) {
        return fail("unterminated subtask_weights_json object");
      }
      if (peek() == ',') {
        ++pos_;
        skip_space();
        continue;
      }
      if (peek() == '}') {
        ++pos_;
        skip_space();
        if (!at_end()) {
          return fail("trailing data after subtask_weights_json");
        }
        return weights;
      }
      return fail("expected ',' or '}' in subtask_weights_json");
    }
  }

 private:
  [[nodiscard]] auto at_end() const noexcept -> bool { return pos_ >= text_.size(); }
  [[nodiscard]] auto peek() const noexcept -> char { return text_[pos_]; }

  void skip_space() noexcept {
    while (!at_end() && is_space(text_[pos_])) {
      ++pos_;
    }
  }

  [[nodiscard]] auto fail(std::string_view message)
      -> std::unexpected<Error> {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, message));
  }

  [[nodiscard]] auto parse_position() -> Result<std::int32_t> {
    if (at_end() || peek() != '"') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask position key must be a quoted decimal string"));
    }
    ++pos_;
    const auto start = pos_;
    while (!at_end() && is_digit(peek())) {
      ++pos_;
    }
    if (start == pos_ || pos_ - start > 4U) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask position key must be 0..1024"));
    }
    const auto digits = text_.substr(start, pos_ - start);
    if (digits.size() > 1U && digits.front() == '0') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask position key has a leading zero"));
    }
    auto value = std::int32_t{0};
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() ||
        value > MAX_SUBTASK_POSITION) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask position key must be 0..1024"));
    }
    if (at_end() || peek() != '"') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask position key must be a quoted decimal string"));
    }
    ++pos_;
    return value;
  }

  [[nodiscard]] auto parse_weight() -> Result<double> {
    const auto start = pos_;
    if (!at_end() && peek() == '-') {
      ++pos_;
    }
    const auto digits_start = pos_;
    while (!at_end() && is_digit(peek())) {
      ++pos_;
    }
    if (digits_start == pos_) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask weight must be a JSON number"));
    }
    if (!at_end() && peek() == '.') {
      ++pos_;
      const auto fraction_start = pos_;
      while (!at_end() && is_digit(peek())) {
        ++pos_;
      }
      if (fraction_start == pos_) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "subtask weight has a trailing decimal point"));
      }
    }
    if (!at_end() && (peek() == 'e' || peek() == 'E')) {
      ++pos_;
      if (!at_end() && (peek() == '+' || peek() == '-')) {
        ++pos_;
      }
      const auto exponent_start = pos_;
      while (!at_end() && is_digit(peek())) {
        ++pos_;
      }
      if (exponent_start == pos_) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "subtask weight has a malformed exponent"));
      }
    }
    const auto token = text_.substr(start, pos_ - start);
    auto value = 0.0;
    const auto parsed = std::from_chars(token.data(), token.data() + token.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() ||
        !std::isfinite(value) || value <= 0.0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask weight must be a positive finite number"));
    }
    return value;
  }

  std::string_view text_;
  std::size_t pos_{0};
};

auto first_failing_verdict(std::span<const TestCaseResult> executed)
    -> cms::judge::wire::Verdict {
  for (const auto& test : executed) {
    if (test.verdict != cms::judge::wire::Verdict::ok) {
      return test.verdict;
    }
  }
  return cms::judge::wire::Verdict::ok;
}

auto effective_weight(const ScoringPolicy& policy, std::int32_t position) -> double {
  const auto found = policy.subtask_weights.find(position);
  return found == policy.subtask_weights.end() ? 1.0 : found->second;
}

}  // namespace

auto submission_status_token(SubmissionStatus status) noexcept -> std::string_view {
  switch (status) {
    case SubmissionStatus::queued:
      return "queued";
    case SubmissionStatus::compiling:
      return "compiling";
    case SubmissionStatus::running:
      return "running";
    case SubmissionStatus::finished:
      return "finished";
    case SubmissionStatus::system_failed:
      return "system_failed";
  }
  return "queued";
}

auto parse_submission_status(std::string_view text) -> Result<SubmissionStatus> {
  for (const auto status : {SubmissionStatus::queued, SubmissionStatus::compiling,
                            SubmissionStatus::running, SubmissionStatus::finished,
                            SubmissionStatus::system_failed}) {
    if (submission_status_token(status) == text) {
      return status;
    }
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown submission status"));
}

auto scoring_mode_token(cms::judge::wire::ScoringMode mode) noexcept -> std::string_view {
  switch (mode) {
    case cms::judge::wire::ScoringMode::best_per_subtask:
      return "best_per_subtask";
    case cms::judge::wire::ScoringMode::best_single_submission:
      return "best_single_submission";
    case cms::judge::wire::ScoringMode::binary:
      return "binary";
    case cms::judge::wire::ScoringMode::unspecified:
      return {};
  }
  return {};
}

auto parse_scoring_mode(std::string_view text) -> Result<cms::judge::wire::ScoringMode> {
  for (const auto mode : {cms::judge::wire::ScoringMode::best_per_subtask,
                          cms::judge::wire::ScoringMode::best_single_submission,
                          cms::judge::wire::ScoringMode::binary}) {
    if (scoring_mode_token(mode) == text) {
      return mode;
    }
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown scoring mode"));
}

auto validate_source_size(std::size_t source_size_bytes) -> Result<void> {
  if (source_size_bytes > MAX_SOURCE_BYTES) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "source_bytes exceeds the 1,048,576 byte (1 MiB) limit"));
  }
  return {};
}

auto parse_subtask_weights_json(std::string_view json_text)
    -> Result<std::map<std::int32_t, double>> {
  auto parser = WeightsParser{json_text};
  auto weights = parser.parse();
  if (!weights.has_value()) {
    return std::unexpected(weights.error());
  }
  if (weights->size() > MAX_SUBTASK_WEIGHT_ENTRIES) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "subtask_weights_json has too many entries"));
  }
  return weights;
}

auto format_subtask_weights_json(const std::map<std::int32_t, double>& weights) -> std::string {
  if (weights.empty()) {
    return "{}";
  }
  auto out = std::string{"{"};
  auto first = true;
  for (const auto& [position, weight] : weights) {
    if (!first) {
      out.push_back(',');
    }
    first = false;
    out.push_back('"');
    out += std::to_string(position);
    out += "\":";
    auto buffer = std::array<char, 64>{};
    const auto converted =
        std::to_chars(buffer.data(), buffer.data() + buffer.size(), weight);
    if (converted.ec == std::errc{}) {
      out.append(buffer.data(), static_cast<std::size_t>(converted.ptr - buffer.data()));
    }
  }
  out.push_back('}');
  return out;
}

auto validate_policy(const ScoringPolicy& policy, std::span<const SubtaskSpec> subtasks)
    -> Result<void> {
  if (policy.mode == cms::judge::wire::ScoringMode::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "scoring mode is unspecified"));
  }
  if (subtasks.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "task declares no subtasks"));
  }
  auto positions = std::map<std::int32_t, const SubtaskSpec*>{};
  for (const auto& subtask : subtasks) {
    if (subtask.position < 0 || subtask.position > MAX_SUBTASK_POSITION) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask position must be 0..1024"));
    }
    if (!is_finite_nonneg(subtask.max_points)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "subtask max_points must be finite and non-negative"));
    }
    if (positions.contains(subtask.position)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "duplicate subtask position " +
                                             std::to_string(subtask.position)));
    }
    positions.emplace(subtask.position, &subtask);
  }
  for (const auto& subtask : subtasks) {
    auto seen_dependencies = std::map<std::int32_t, bool>{};
    for (const auto dependency : subtask.depends_on_positions) {
      if (dependency == subtask.position) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "subtask " + std::to_string(subtask.position) +
                                               " depends on itself"));
      }
      if (dependency > subtask.position) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "subtask " + std::to_string(subtask.position) +
                                               " has a forward dependency on subtask " +
                                               std::to_string(dependency)));
      }
      if (!seen_dependencies.emplace(dependency, true).second) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "subtask " + std::to_string(subtask.position) +
                                               " lists duplicate dependency " +
                                               std::to_string(dependency)));
      }
      if (!positions.contains(dependency)) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "subtask " + std::to_string(subtask.position) +
                                               " depends on unknown subtask " +
                                               std::to_string(dependency)));
      }
    }
  }
  for (const auto& [position, weight] : policy.subtask_weights) {
    if (!positions.contains(position)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "weight names unknown subtask " +
                                             std::to_string(position)));
    }
    if (!std::isfinite(weight) || weight <= 0.0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "weight for subtask " + std::to_string(position) +
                                             " must be positive and finite"));
    }
  }
  return {};
}

auto score_run(const ScoringPolicy& policy, std::span<const SubtaskSpec> subtasks,
               std::span<const TestCaseResult> results) -> Result<RunScore> {
  if (auto valid = validate_policy(policy, subtasks); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto by_position = std::map<std::int32_t, const SubtaskSpec*>{};
  for (const auto& subtask : subtasks) {
    by_position.emplace(subtask.position, &subtask);
  }
  auto grouped = std::map<std::int32_t, std::vector<TestCaseResult>>{};
  auto seen = std::map<std::pair<std::int32_t, std::int32_t>, bool>{};
  for (const auto& result : results) {
    if (!by_position.contains(result.subtask_position)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "result names unknown subtask " +
                                             std::to_string(result.subtask_position)));
    }
    if (result.test_ordinal <= 0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "test_ordinal must be positive"));
    }
    if (result.verdict == cms::judge::wire::Verdict::unspecified) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "result verdict is unspecified"));
    }
    if (result.time_ms < 0 || result.memory_kb < 0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "result time and memory must be non-negative"));
    }
    if (!std::isfinite(result.score_fraction) || result.score_fraction < 0.0 ||
        result.score_fraction > 1.0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "score_fraction must be finite in [0, 1]"));
    }
    if (!seen.emplace(std::pair{result.subtask_position, result.test_ordinal}, true).second) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "duplicate testcase result for subtask " +
                                             std::to_string(result.subtask_position) + " test " +
                                             std::to_string(result.test_ordinal)));
    }
    grouped[result.subtask_position].push_back(result);
  }

  auto ordered = std::vector<const SubtaskSpec*>{};
  ordered.reserve(subtasks.size());
  for (const auto& subtask : subtasks) {
    ordered.push_back(&subtask);
  }
  std::sort(ordered.begin(), ordered.end(), [](const auto* left, const auto* right) {
    return left->position < right->position;
  });

  auto score = RunScore{};
  auto passed = std::map<std::int32_t, cms::judge::wire::Verdict>{};
  double max_score = 0.0;
  double earned_total = 0.0;
  auto all_full = true;
  for (const auto* subtask : ordered) {
    const auto weight = effective_weight(policy, subtask->position);
    const auto effective_max = subtask->max_points * weight;
    max_score += effective_max;

    auto skipped_verdict = std::optional<cms::judge::wire::Verdict>{};
    for (const auto dependency : subtask->depends_on_positions) {
      const auto found = passed.find(dependency);
      const auto dependency_verdict = found == passed.end()
                                          ? cms::judge::wire::Verdict::unspecified
                                          : found->second;
      if (dependency_verdict != cms::judge::wire::Verdict::ok) {
        skipped_verdict = dependency_verdict;
        break;
      }
    }
    if (skipped_verdict.has_value()) {
      auto verdict = *skipped_verdict == cms::judge::wire::Verdict::unspecified
                         ? cms::judge::wire::Verdict::partially_correct
                         : *skipped_verdict;
      if (verdict == cms::judge::wire::Verdict::ok) {
        verdict = cms::judge::wire::Verdict::partially_correct;
      }
      score.subtasks.push_back(SubtaskScore{
          .subtask_position = subtask->position,
          .earned_points = 0.0,
          .max_points = effective_max,
          .aggregate_verdict = verdict,
          .short_circuited = true,
          .testcases = {},
      });
      passed.emplace(subtask->position, verdict);
      all_full = false;
      continue;
    }

    auto tests = grouped[subtask->position];
    std::sort(tests.begin(), tests.end(), [](const auto& left, const auto& right) {
      return left.test_ordinal < right.test_ordinal;
    });
    auto executed = std::vector<TestCaseResult>{};
    executed.reserve(tests.size());
    auto dropped = false;
    for (std::size_t index = 0; index < tests.size(); ++index) {
      executed.push_back(tests[index]);
      if (policy.fail_fast_subtask && tests[index].verdict != cms::judge::wire::Verdict::ok) {
        dropped = index + 1 < tests.size();
        break;
      }
    }

    auto verdict = cms::judge::wire::Verdict::check_failed;
    auto fraction = 0.0;
    auto short_circuited = false;
    if (executed.empty()) {
      verdict = cms::judge::wire::Verdict::check_failed;
      fraction = 0.0;
    } else {
      fraction = 1.0;
      for (const auto& test : executed) {
        fraction = std::min(fraction, test.score_fraction);
      }
      const auto failing = first_failing_verdict(executed);
      if (failing != cms::judge::wire::Verdict::ok) {
        verdict = failing;
        short_circuited = dropped;
      } else if (fraction >= 1.0) {
        verdict = cms::judge::wire::Verdict::ok;
      } else {
        verdict = cms::judge::wire::Verdict::partially_correct;
      }
    }
    const auto earned = effective_max * fraction;
    earned_total += earned;
    if (verdict != cms::judge::wire::Verdict::ok || short_circuited) {
      all_full = false;
    }
    passed.emplace(subtask->position, verdict);
    score.subtasks.push_back(SubtaskScore{
        .subtask_position = subtask->position,
        .earned_points = earned,
        .max_points = effective_max,
        .aggregate_verdict = verdict,
        .short_circuited = short_circuited,
        .testcases = std::move(executed),
    });
  }

  score.max_score = max_score;
  if (policy.mode == cms::judge::wire::ScoringMode::binary) {
    if (all_full && score.subtasks.size() == subtasks.size()) {
      score.total_score = max_score;
      score.verdict = cms::judge::wire::Verdict::ok;
    } else {
      score.total_score = 0.0;
      score.verdict = cms::judge::wire::Verdict::unspecified;
      for (const auto& subtask : score.subtasks) {
        if (subtask.aggregate_verdict != cms::judge::wire::Verdict::ok) {
          score.verdict = subtask.aggregate_verdict;
          break;
        }
      }
      if (score.verdict == cms::judge::wire::Verdict::unspecified) {
        score.verdict = cms::judge::wire::Verdict::partially_correct;
      }
    }
  } else {
    score.total_score = earned_total;
    score.verdict = cms::judge::wire::Verdict::ok;
    for (const auto& subtask : score.subtasks) {
      if (subtask.aggregate_verdict != cms::judge::wire::Verdict::ok || subtask.short_circuited) {
        score.verdict = subtask.aggregate_verdict == cms::judge::wire::Verdict::ok
                            ? cms::judge::wire::Verdict::partially_correct
                            : subtask.aggregate_verdict;
        break;
      }
    }
  }
  apply_diagnostics_policy(policy, score);
  return score;
}

void apply_diagnostics_policy(const ScoringPolicy& policy, RunScore& score) {
  if (policy.expose_full_test_diagnostics) {
    return;
  }
  for (auto& subtask : score.subtasks) {
    auto first_failure = subtask.testcases.end();
    for (auto it = subtask.testcases.begin(); it != subtask.testcases.end(); ++it) {
      if (it->verdict != cms::judge::wire::Verdict::ok) {
        first_failure = it;
        break;
      }
    }
    for (auto it = subtask.testcases.begin(); it != subtask.testcases.end(); ++it) {
      if (it != first_failure) {
        it->checker_message.clear();
      }
    }
  }
}

auto select_best_single_submission(std::span<const RunScore> runs)
    -> std::optional<std::size_t> {
  if (runs.empty()) {
    return std::nullopt;
  }
  auto best = std::size_t{0};
  for (std::size_t index = 1; index < runs.size(); ++index) {
    if (runs[index].total_score > runs[best].total_score) {
      best = index;
    }
  }
  return best;
}

auto apply_mode_to_runs(const ScoringPolicy& policy, std::span<const RunScore> runs)
    -> std::optional<RunScore> {
  if (runs.empty()) {
    return std::nullopt;
  }
  if (policy.mode == cms::judge::wire::ScoringMode::best_per_subtask) {
    auto merged = RunScore{};
    auto positions = std::map<std::int32_t, std::size_t>{};
    for (const auto& run : runs) {
      for (const auto& subtask : run.subtasks) {
        const auto found = positions.find(subtask.subtask_position);
        if (found == positions.end()) {
          positions.emplace(subtask.subtask_position, merged.subtasks.size());
          merged.subtasks.push_back(subtask);
          continue;
        }
        auto& current = merged.subtasks[found->second];
        if (subtask.earned_points > current.earned_points) {
          current = subtask;
        }
      }
    }
    std::sort(merged.subtasks.begin(), merged.subtasks.end(),
              [](const auto& left, const auto& right) {
                return left.subtask_position < right.subtask_position;
              });
    merged.total_score = 0.0;
    merged.max_score = 0.0;
    for (const auto& subtask : merged.subtasks) {
      merged.total_score += subtask.earned_points;
      merged.max_score += subtask.max_points;
    }
    merged.verdict = cms::judge::wire::Verdict::ok;
    for (const auto& subtask : merged.subtasks) {
      if (subtask.aggregate_verdict != cms::judge::wire::Verdict::ok || subtask.short_circuited) {
        merged.verdict = subtask.aggregate_verdict == cms::judge::wire::Verdict::ok
                             ? cms::judge::wire::Verdict::partially_correct
                             : subtask.aggregate_verdict;
        break;
      }
    }
    return merged;
  }
  const auto best = select_best_single_submission(runs);
  auto chosen = runs[*best];
  if (policy.mode == cms::judge::wire::ScoringMode::binary) {
    const auto is_full = chosen.verdict == cms::judge::wire::Verdict::ok &&
                         chosen.total_score >= chosen.max_score && chosen.max_score > 0.0;
    if (is_full) {
      chosen.total_score = chosen.max_score;
      chosen.verdict = cms::judge::wire::Verdict::ok;
    } else {
      chosen.total_score = 0.0;
    }
  }
  return chosen;
}

}  // namespace cms::submission
