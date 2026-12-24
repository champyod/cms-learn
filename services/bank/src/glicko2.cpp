#include <cms/bank/glicko2.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/db/pg_pool.hpp>

namespace cms::bank {
namespace {

constexpr std::string_view IDEMPOTENCY_RPC = "RecordOutcomeForMastery";
constexpr std::int64_t IDEMPOTENCY_TTL_HOURS = 168;

[[nodiscard]] auto principal_lock_key(std::string_view principal_id) -> std::int64_t {
  std::array<unsigned char, crypto_generichash_BYTES> digest{};
  const std::string_view domain = "mastery:";
  std::string material{domain};
  material.append(principal_id);
  crypto_generichash(digest.data(), digest.size(),
                            reinterpret_cast<const unsigned char*>(material.data()),
                            material.size(), nullptr, 0);
  std::uint64_t key = 0;
  for (std::size_t i = 0; i < 8U; ++i) {
    key = (key << 8U) | digest[i];
  }
  return static_cast<std::int64_t>(key);
}

[[nodiscard]] auto outcome_fingerprint(std::string_view principal_id, std::string_view task_id,
                                       std::int32_t task_version, double normalized_score)
    -> std::string {
  std::string payload;
  payload.append(principal_id);
  payload.push_back('|');
  payload.append(task_id);
  payload.push_back('|');
  payload += std::to_string(task_version);
  payload.push_back('|');
  std::array<char, 64> buf{};
  const auto [ptr, ec] =
      std::to_chars(buf.data(), buf.data() + buf.size(), normalized_score, std::chars_format::fixed, 12);
  if (ec == std::errc{}) {
    payload.append(buf.data(), static_cast<std::size_t>(ptr - buf.data()));
  }
  std::array<unsigned char, crypto_generichash_BYTES> digest{};
  crypto_generichash(digest.data(), digest.size(),
                            reinterpret_cast<const unsigned char*>(payload.data()),
                            payload.size(), nullptr, 0);
  static constexpr std::array<char, 16> HEX{'0', '1', '2', '3', '4', '5', '6', '7',
                                            '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  std::string out;
  out.reserve(digest.size() * 2U);
  for (const unsigned char byte : digest) {
    const unsigned value = static_cast<unsigned>(byte);
    out.push_back(HEX[(value >> 4U) & 0x0FU]);
    out.push_back(HEX[value & 0x0FU]);
  }
  return out;
}

[[nodiscard]] auto is_valid_uuid(std::string_view text) noexcept -> bool {
  if (text.size() != 36U) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (i == 8U || i == 13U || i == 18U || i == 23U) {
      if (ch != '-') {
        return false;
      }
      continue;
    }
    const bool is_hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                        (ch >= 'A' && ch <= 'F');
    if (!is_hex) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] auto parse_double_exact(std::string_view text) -> Result<double> {
  std::string copy{text};
  char* end = nullptr;
  const double value = std::strtod(copy.c_str(), &end);
  if (end != copy.c_str() + copy.size() || !std::isfinite(value)) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "non-finite or malformed float read from database"));
  }
  return value;
}

[[nodiscard]] auto parse_int32_exact(std::string_view text) -> Result<std::int32_t> {
  std::int32_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "malformed integer read from database"));
  }
  return value;
}

[[nodiscard]] auto parse_pg_text_array(std::string_view literal) -> std::vector<std::string> {
  std::vector<std::string> out;
  if (literal.size() < 2U || literal.front() != '{' || literal.back() != '}') {
    return out;
  }
  const std::string_view body = literal.substr(1U, literal.size() - 2U);
  if (body.empty()) {
    return out;
  }
  std::size_t i = 0;
  while (i < body.size()) {
    std::string item;
    if (body[i] == '"') {
      ++i;
      while (i < body.size() && body[i] != '"') {
        if (body[i] == '\\' && i + 1U < body.size()) {
          ++i;
        }
        item.push_back(body[i]);
        ++i;
      }
      if (i < body.size()) {
        ++i;
      }
    } else {
      const std::size_t start = i;
      while (i < body.size() && body[i] != ',') {
        ++i;
      }
      item.assign(body.substr(start, i - start));
    }
    out.push_back(std::move(item));
    if (i < body.size() && body[i] == ',') {
      ++i;
    }
  }
  return out;
}

[[nodiscard]] auto encode_pg_text_array(std::span<const std::string> values) -> std::string {
  std::string out = "{";
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0U) {
      out.push_back(',');
    }
    out.push_back('"');
    for (const char ch : values[i]) {
      if (ch == '\\' || ch == '"') {
        out.push_back('\\');
      }
      out.push_back(ch);
    }
    out.push_back('"');
  }
  out.push_back('}');
  return out;
}

[[nodiscard]] auto format_double(double value) -> std::string {
  std::array<char, 64> buf{};
  const auto [ptr, ec] =
      std::to_chars(buf.data(), buf.data() + buf.size(), value, std::chars_format::general, 17);
  if (ec != std::errc{}) {
    return "0";
  }
  return std::string{buf.data(), static_cast<std::size_t>(ptr - buf.data())};
}

[[nodiscard]] auto glicko_g(double phi) noexcept -> double {
  const double denom = 1.0 + (3.0 * phi * phi) / (std::numbers::pi * std::numbers::pi);
  return 1.0 / std::sqrt(denom);
}

[[nodiscard]] auto glicko_e(double mu, double mu_j, double phi_j) noexcept -> double {
  return 1.0 / (1.0 + std::exp(-glicko_g(phi_j) * (mu - mu_j)));
}

[[nodiscard]] auto clamp_rd(double rd) noexcept -> double {
  return std::clamp(rd, GLICKO2_MIN_RD, GLICKO2_MAX_RD);
}

[[nodiscard]] auto solve_volatility(double sigma, double phi, double v, double delta, double tau)
    -> Result<double> {
  const double a = std::log(sigma * sigma);
  const double tau_sq = tau * tau;
  const double phi_sq = phi * phi;
  const double delta_sq = delta * delta;

  const auto f = [&](double x) -> double {
    const double exp_x = std::exp(x);
    const double num1 = exp_x * (delta_sq - phi_sq - v - exp_x);
    const double den1 = 2.0 * (phi_sq + v + exp_x) * (phi_sq + v + exp_x);
    return (num1 / den1) - ((x - a) / tau_sq);
  };

  double cap_a = a;
  double cap_b = 0.0;
  if (delta_sq > phi_sq + v) {
    cap_b = std::log(delta_sq - phi_sq - v);
  } else {
    int k = 1;
    while (k <= GLICKO2_MAX_ITERATIONS && f(a - static_cast<double>(k) * tau) < 0.0) {
      ++k;
    }
    if (k > GLICKO2_MAX_ITERATIONS) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "glicko-2 volatility bracket did not converge"));
    }
    cap_b = a - static_cast<double>(k) * tau;
  }

  double f_a = f(cap_a);
  double f_b = f(cap_b);
  if (!std::isfinite(f_a) || !std::isfinite(f_b)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 volatility objective became non-finite"));
  }

  int iter = 0;
  while (std::abs(cap_b - cap_a) > GLICKO2_EPSILON && iter < GLICKO2_MAX_ITERATIONS) {
    const double diff = f_b - f_a;
    if (diff == 0.0 || !std::isfinite(diff)) {
      break;
    }
    const double cap_c = cap_a + ((cap_a - cap_b) * f_a) / diff;
    const double f_c = f(cap_c);
    if (!std::isfinite(f_c)) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "glicko-2 volatility root became non-finite"));
    }
    if (f_c * f_b <= 0.0) {
      cap_a = cap_b;
      f_a = f_b;
    } else {
      f_a /= 2.0;
    }
    cap_b = cap_c;
    f_b = f_c;
    ++iter;
  }

  if (iter >= GLICKO2_MAX_ITERATIONS && std::abs(cap_b - cap_a) > GLICKO2_EPSILON * 100.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 Illinois solver exceeded max iterations"));
  }
  const double next_sigma = std::exp(cap_a / 2.0);
  if (!std::isfinite(next_sigma) || next_sigma <= 0.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 produced non-finite volatility"));
  }
  return next_sigma;
}

[[nodiscard]] auto read_rating_row(const cms::db::PgResult& res, int row, int col_offset)
    -> Result<GlickoRating> {
  auto r = parse_double_exact(res.text(row, col_offset));
  auto rd = parse_double_exact(res.text(row, col_offset + 1));
  auto vol = parse_double_exact(res.text(row, col_offset + 2));
  auto count = parse_int32_exact(res.text(row, col_offset + 3));
  if (!r.has_value()) {
    return std::unexpected(r.error());
  }
  if (!rd.has_value()) {
    return std::unexpected(rd.error());
  }
  if (!vol.has_value()) {
    return std::unexpected(vol.error());
  }
  if (!count.has_value()) {
    return std::unexpected(count.error());
  }
  return GlickoRating{
      .rating = *r,
      .rating_deviation = *rd,
      .volatility = *vol,
      .sample_count = *count,
      .updated_at = std::string{res.text(row, col_offset + 4)},
  };
}

[[nodiscard]] auto load_overall_in_tx(cms::db::PgTransaction& tx, std::string_view principal_id)
    -> Result<GlickoRating> {
  const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(principal_id)};
  auto res = tx.exec_params(
      "SELECT rating::text, rating_deviation::text, volatility::text, sample_count,"
      " updated_at::text FROM user_overall_ratings WHERE principal_id = $1::uuid FOR UPDATE",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return GlickoRating{};
  }
  return read_rating_row(*res, 0, 0);
}

[[nodiscard]] auto save_overall_in_tx(cms::db::PgTransaction& tx, std::string_view principal_id,
                                      const GlickoRating& rating) -> Result<GlickoRating> {
  const std::array<cms::db::PgParam, 5> params{
      cms::db::PgParam::text(principal_id),
      cms::db::PgParam::text(format_double(rating.rating)),
      cms::db::PgParam::text(format_double(rating.rating_deviation)),
      cms::db::PgParam::text(format_double(rating.volatility)),
      cms::db::PgParam::int32(rating.sample_count),
  };
  auto res = tx.exec_params(
      "INSERT INTO user_overall_ratings (principal_id, rating, rating_deviation, volatility,"
      " sample_count, updated_at)"
      " VALUES ($1::uuid, $2::float8, $3::float8, $4::float8, $5::int4, now())"
      " ON CONFLICT (principal_id) DO UPDATE SET"
      "   rating = EXCLUDED.rating,"
      "   rating_deviation = EXCLUDED.rating_deviation,"
      "   volatility = EXCLUDED.volatility,"
      "   sample_count = EXCLUDED.sample_count,"
      "   updated_at = now()"
      " RETURNING rating::text, rating_deviation::text, volatility::text, sample_count,"
      " updated_at::text",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to upsert overall rating"));
  }
  return read_rating_row(*res, 0, 0);
}

[[nodiscard]] auto load_topic_in_tx(cms::db::PgTransaction& tx, std::string_view principal_id,
                                    std::string_view topic_id) -> Result<GlickoRating> {
  const std::array<cms::db::PgParam, 2> params{cms::db::PgParam::text(principal_id),
                                               cms::db::PgParam::text(topic_id)};
  auto res = tx.exec_params(
      "SELECT rating::text, rating_deviation::text, volatility::text, sample_count,"
      " updated_at::text FROM user_topic_ratings"
      " WHERE principal_id = $1::uuid AND topic_id = $2 FOR UPDATE",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return GlickoRating{};
  }
  return read_rating_row(*res, 0, 0);
}

[[nodiscard]] auto save_topic_in_tx(cms::db::PgTransaction& tx, std::string_view principal_id,
                                    std::string_view topic_id, const GlickoRating& rating)
    -> Result<TopicMastery> {
  const std::array<cms::db::PgParam, 6> params{
      cms::db::PgParam::text(principal_id),
      cms::db::PgParam::text(topic_id),
      cms::db::PgParam::text(format_double(rating.rating)),
      cms::db::PgParam::text(format_double(rating.rating_deviation)),
      cms::db::PgParam::text(format_double(rating.volatility)),
      cms::db::PgParam::int32(rating.sample_count),
  };
  auto res = tx.exec_params(
      "INSERT INTO user_topic_ratings (principal_id, topic_id, rating, rating_deviation,"
      " volatility, sample_count, updated_at)"
      " VALUES ($1::uuid, $2, $3::float8, $4::float8, $5::float8, $6::int4, now())"
      " ON CONFLICT (principal_id, topic_id) DO UPDATE SET"
      "   rating = EXCLUDED.rating,"
      "   rating_deviation = EXCLUDED.rating_deviation,"
      "   volatility = EXCLUDED.volatility,"
      "   sample_count = EXCLUDED.sample_count,"
      "   updated_at = now()"
      " RETURNING rating::text, rating_deviation::text, volatility::text, sample_count,"
      " updated_at::text",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to upsert topic rating"));
  }
  auto saved = read_rating_row(*res, 0, 0);
  if (!saved.has_value()) {
    return std::unexpected(saved.error());
  }
  return TopicMastery{.topic_id = std::string{topic_id}, .rating = std::move(*saved)};
}

[[nodiscard]] auto load_mastery_profile_conn(cms::db::PgConnection& conn,
                                             std::string_view principal_id)
    -> Result<MasteryProfile> {
  MasteryProfile profile;
  const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(principal_id)};
  auto overall_res = conn.exec_params(
      "SELECT rating::text, rating_deviation::text, volatility::text, sample_count,"
      " updated_at::text FROM user_overall_ratings WHERE principal_id = $1::uuid",
      params);
  if (!overall_res.has_value()) {
    return std::unexpected(overall_res.error());
  }
  if (overall_res->row_count() > 0) {
    auto loaded = read_rating_row(*overall_res, 0, 0);
    if (!loaded.has_value()) {
      return std::unexpected(loaded.error());
    }
    profile.overall = std::move(*loaded);
  }
  auto topics_res = conn.exec_params(
      "SELECT topic_id, rating::text, rating_deviation::text, volatility::text, sample_count,"
      " updated_at::text FROM user_topic_ratings WHERE principal_id = $1::uuid"
      " ORDER BY rating ASC, topic_id ASC",
      params);
  if (!topics_res.has_value()) {
    return std::unexpected(topics_res.error());
  }
  profile.topics.reserve(static_cast<std::size_t>(topics_res->row_count()));
  for (int row = 0; row < topics_res->row_count(); ++row) {
    auto loaded = read_rating_row(*topics_res, row, 1);
    if (!loaded.has_value()) {
      return std::unexpected(loaded.error());
    }
    profile.topics.push_back(TopicMastery{
        .topic_id = std::string{topics_res->text(row, 0)},
        .rating = std::move(*loaded),
    });
  }
  return profile;
}

}  // namespace

auto validate_glicko_rating(const GlickoRating& rating) -> Result<void> {
  if (!std::isfinite(rating.rating) || !std::isfinite(rating.rating_deviation) ||
      !std::isfinite(rating.volatility)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 rating values must be finite"));
  }
  if (rating.rating_deviation <= 0.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 rating_deviation must be > 0"));
  }
  if (rating.volatility <= 0.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 volatility must be > 0"));
  }
  if (rating.sample_count < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 sample_count must be >= 0"));
  }
  return {};
}

auto update_glicko2(const GlickoRating& current, std::span<const GlickoOutcome> outcomes,
                    double tau) -> Result<GlickoRating> {
  if (auto valid = validate_glicko_rating(current); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (!std::isfinite(tau) || tau <= 0.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 tau must be finite and > 0"));
  }
  for (const auto& outcome : outcomes) {
    if (!std::isfinite(outcome.opponent_rating) || !std::isfinite(outcome.opponent_rd) ||
        !std::isfinite(outcome.score)) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "glicko-2 outcome values must be finite"));
    }
    if (outcome.opponent_rd <= 0.0) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "glicko-2 opponent_rd must be > 0"));
    }
    if (outcome.score < 0.0 || outcome.score > 1.0) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "glicko-2 score must lie in [0.0, 1.0]"));
    }
  }

  const double mu = (current.rating - 1500.0) / GLICKO2_SCALE;
  const double phi = current.rating_deviation / GLICKO2_SCALE;
  const double sigma = current.volatility;

  if (outcomes.empty()) {
    const double phi_star = std::sqrt(phi * phi + sigma * sigma);
    return GlickoRating{
        .rating = current.rating,
        .rating_deviation = clamp_rd(phi_star * GLICKO2_SCALE),
        .volatility = sigma,
        .sample_count = current.sample_count,
        .updated_at = current.updated_at,
    };
  }

  double v_inv = 0.0;
  double delta_sum = 0.0;
  for (const auto& outcome : outcomes) {
    const double mu_j = (outcome.opponent_rating - 1500.0) / GLICKO2_SCALE;
    const double phi_j = outcome.opponent_rd / GLICKO2_SCALE;
    const double g = glicko_g(phi_j);
    const double e = glicko_e(mu, mu_j, phi_j);
    v_inv += g * g * e * (1.0 - e);
    delta_sum += g * (outcome.score - e);
  }
  if (!std::isfinite(v_inv) || v_inv <= 0.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 variance estimate is degenerate"));
  }
  const double v = 1.0 / v_inv;
  const double delta = v * delta_sum;

  auto next_sigma = solve_volatility(sigma, phi, v, delta, tau);
  if (!next_sigma.has_value()) {
    return std::unexpected(next_sigma.error());
  }
  const double phi_star = std::sqrt(phi * phi + (*next_sigma) * (*next_sigma));
  const double phi_prime = 1.0 / std::sqrt((1.0 / (phi_star * phi_star)) + (1.0 / v));
  const double mu_prime = mu + phi_prime * phi_prime * delta_sum;

  const double next_rating = GLICKO2_SCALE * mu_prime + 1500.0;
  const double next_rd = clamp_rd(GLICKO2_SCALE * phi_prime);
  if (!std::isfinite(next_rating) || !std::isfinite(next_rd)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "glicko-2 update produced non-finite rating"));
  }

  return GlickoRating{
      .rating = next_rating,
      .rating_deviation = next_rd,
      .volatility = *next_sigma,
      .sample_count = current.sample_count + static_cast<std::int32_t>(outcomes.size()),
      .updated_at = "",
  };
}

auto predict_solve_probability(double player_rating, double task_difficulty, double task_rd)
    -> Result<double> {
  if (!std::isfinite(player_rating) || !std::isfinite(task_difficulty) || !std::isfinite(task_rd) ||
      task_rd <= 0.0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "predict_solve_probability requires finite inputs and rd > 0"));
  }
  const double mu = (player_rating - 1500.0) / GLICKO2_SCALE;
  const double mu_j = (task_difficulty - 1500.0) / GLICKO2_SCALE;
  const double phi_j = task_rd / GLICKO2_SCALE;
  const double prob = glicko_e(mu, mu_j, phi_j);
  if (!std::isfinite(prob)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "predicted solve probability became non-finite"));
  }
  return prob;
}

auto rank_flow_zone_candidates(const GlickoRating& overall_rating,
                               std::span<const TopicMastery> topic_ratings,
                               std::span<const std::string> stage_topic_ids,
                               std::span<const FlowCandidate> candidates,
                               std::span<const std::string> solved_task_ids, double min_prob,
                               double max_prob, std::int32_t limit)
    -> Result<std::vector<RecommendedTask>> {
  if (auto valid = validate_glicko_rating(overall_rating); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (!std::isfinite(min_prob) || !std::isfinite(max_prob) || min_prob <= 0.0 ||
      max_prob >= 1.0 || min_prob > max_prob) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid flow-zone solve probability band"));
  }
  if (limit <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "limit must be positive"));
  }

  std::map<std::string, double> rating_by_topic;
  for (const auto& entry : topic_ratings) {
    if (auto valid = validate_glicko_rating(entry.rating); !valid.has_value()) {
      return std::unexpected(valid.error());
    }
    rating_by_topic[entry.topic_id] = entry.rating.rating;
  }
  const std::set<std::string> stage_filter(stage_topic_ids.begin(), stage_topic_ids.end());
  const std::set<std::string> solved(solved_task_ids.begin(), solved_task_ids.end());

  struct RankedEntry {
    RecommendedTask rec;
    bool in_band{false};
    double focus_rating{GLICKO2_DEFAULT_RATING};
    double band_distance{0.0};
  };

  std::vector<RankedEntry> ranked;
  ranked.reserve(candidates.size());
  for (const auto& candidate : candidates) {
    if (solved.contains(candidate.task_id)) {
      continue;
    }
    std::string focus_topic;
    double focus_rating = std::numeric_limits<double>::infinity();
    for (const auto& topic_id : candidate.topic_ids) {
      if (!stage_filter.empty() && !stage_filter.contains(topic_id)) {
        continue;
      }
      const auto it = rating_by_topic.find(topic_id);
      const double tr = it == rating_by_topic.end() ? GLICKO2_DEFAULT_RATING : it->second;
      if (tr < focus_rating || (tr == focus_rating && (focus_topic.empty() || topic_id < focus_topic))) {
        focus_rating = tr;
        focus_topic = topic_id;
      }
    }
    if (focus_topic.empty()) {
      continue;
    }
    auto prob = predict_solve_probability(overall_rating.rating,
                                          static_cast<double>(candidate.difficulty),
                                          GLICKO2_TASK_RD);
    if (!prob.has_value()) {
      return std::unexpected(prob.error());
    }
    const bool in_band = (*prob >= min_prob && *prob <= max_prob);
    const double target = (min_prob + max_prob) / 2.0;
    ranked.push_back(RankedEntry{
        .rec = RecommendedTask{
            .task = candidate,
            .focus_topic_id = std::move(focus_topic),
            .predicted_solve_probability = *prob,
        },
        .in_band = in_band,
        .focus_rating = focus_rating,
        .band_distance = std::abs(*prob - target),
    });
  }

  std::ranges::sort(ranked, [](const RankedEntry& a, const RankedEntry& b) {
    if (a.in_band != b.in_band) {
      return a.in_band;
    }
    if (a.focus_rating != b.focus_rating) {
      return a.focus_rating < b.focus_rating;
    }
    if (a.band_distance != b.band_distance) {
      return a.band_distance < b.band_distance;
    }
    return a.rec.task.task_id < b.rec.task.task_id;
  });

  const std::size_t max_items = std::min(ranked.size(), static_cast<std::size_t>(limit));
  std::vector<RecommendedTask> out;
  out.reserve(max_items);
  for (std::size_t i = 0; i < max_items; ++i) {
    out.push_back(std::move(ranked[i].rec));
  }
  return out;
}

[[nodiscard]] auto can_read_mastery(const cms::authz::ActorContext& actor, std::string_view principal_id)
    -> bool {
  if (actor.kind == cms::authz::ActorKind::unspecified || actor.principal_id.empty() ||
      !actor.effective_caps.has(cms::authz::Capability::content_read)) {
    return false;
  }
  if (actor.kind == cms::authz::ActorKind::admin || actor.kind == cms::authz::ActorKind::service) {
    return true;
  }
  return actor.principal_id == principal_id;
}

auto get_mastery_profile(const cms::authz::ActorContext& actor, cms::db::PgPool& pool,
                         std::string_view principal_id) -> Result<MasteryProfile> {
  if (!is_valid_uuid(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (!can_read_mastery(actor, principal_id)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "actor may not read this mastery profile"));
  }
  auto conn = pool.acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  return load_mastery_profile_conn(*conn, principal_id);
}

auto record_outcome_for_mastery(const cms::authz::ActorContext& actor, cms::db::PgPool& pool,
                                const RecordMasteryOutcomeInput& input)
    -> Result<RecordMasteryOutcomeResult> {
  if (actor.kind != cms::authz::ActorKind::service ||
      (actor.service_name != "submission" && actor.service_name != "judge") ||
      !actor.effective_caps.has(cms::authz::Capability::content_write)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "only submission or judge service actors with content:write may record mastery outcomes"));
  }
  if (!input.caller_service.empty() && input.caller_service != actor.service_name) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "caller_service does not match the authenticated service"));
  }
  if (!is_valid_uuid(input.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (input.task_id.empty() || input.task_version <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "task_id and positive task_version are required"));
  }
  if (!std::isfinite(input.normalized_score) || input.normalized_score < 0.0 ||
      input.normalized_score > 1.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "normalized_score must lie in [0.0, 1.0]"));
  }
  const std::string caller = actor.service_name;

  auto conn = pool.acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  if (auto locked = tx->acquire_advisory_xact_lock(principal_lock_key(input.principal_id));
      !locked.has_value()) {
    return std::unexpected(locked.error());
  }
  const std::string fingerprint =
      outcome_fingerprint(input.principal_id, input.task_id, input.task_version,
                          input.normalized_score);

  if (!input.idempotency_key.empty()) {
    const std::array<cms::db::PgParam, 3> idem_params{
        cms::db::PgParam::text(caller),
        cms::db::PgParam::text(IDEMPOTENCY_RPC),
        cms::db::PgParam::text(input.idempotency_key),
    };
    auto existing = tx->exec_params(
        "SELECT response_ref FROM idempotency_keys"
        " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
        "   AND expires_at > now()",
        idem_params);
    if (!existing.has_value()) {
      return std::unexpected(existing.error());
    }
    if (existing->row_count() > 0) {
      if (std::string_view{existing->text(0, 0)} != fingerprint) {
        return std::unexpected(Error::make(
            ErrorCode::conflict, "idempotency key reused with a different outcome payload"));
      }
      auto profile = load_mastery_profile_conn(tx->connection(), input.principal_id);
      if (!profile.has_value()) {
        return std::unexpected(profile.error());
      }
      if (auto committed = tx->commit(); !committed.has_value()) {
        return std::unexpected(committed.error());
      }
      return RecordMasteryOutcomeResult{
          .updated_overall = std::move(profile->overall),
          .updated_topics = std::move(profile->topics),
          .replayed = true,
      };
    }
    // Expired rows keep the primary key occupied; delete them so INSERT stays insert-only.
    auto purged = tx->exec_params(
        "DELETE FROM idempotency_keys WHERE caller_service = $1 AND rpc_name = $2"
        " AND idempotency_key = $3 AND expires_at <= now()",
        idem_params);
    if (!purged.has_value()) {
      return std::unexpected(purged.error());
    }
  }

  const std::array<cms::db::PgParam, 2> task_params{
      cms::db::PgParam::text(input.task_id),
      cms::db::PgParam::int32(input.task_version),
  };
  auto task_res = tx->exec_params(
      "SELECT difficulty, topic_ids::text FROM task_revisions"
      " WHERE task_id = $1 AND task_version = $2",
      task_params);
  if (!task_res.has_value()) {
    return std::unexpected(task_res.error());
  }
  if (task_res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "task revision not found"));
  }
  auto difficulty = parse_int32_exact(task_res->text(0, 0));
  if (!difficulty.has_value()) {
    return std::unexpected(difficulty.error());
  }
  auto topics = parse_pg_text_array(task_res->text(0, 1));
  std::ranges::sort(topics);
  topics.erase(std::ranges::unique(topics).begin(), topics.end());

  const std::array<GlickoOutcome, 1> outcomes{GlickoOutcome{
      .opponent_rating = static_cast<double>(*difficulty),
      .opponent_rd = GLICKO2_TASK_RD,
      .score = input.normalized_score,
  }};

  auto current_overall = load_overall_in_tx(*tx, input.principal_id);
  if (!current_overall.has_value()) {
    return std::unexpected(current_overall.error());
  }
  auto next_overall = update_glicko2(*current_overall, outcomes);
  if (!next_overall.has_value()) {
    return std::unexpected(next_overall.error());
  }
  auto saved_overall = save_overall_in_tx(*tx, input.principal_id, *next_overall);
  if (!saved_overall.has_value()) {
    return std::unexpected(saved_overall.error());
  }

  std::vector<TopicMastery> updated_topics;
  updated_topics.reserve(topics.size());
  for (const auto& topic_id : topics) {
    auto current_topic = load_topic_in_tx(*tx, input.principal_id, topic_id);
    if (!current_topic.has_value()) {
      return std::unexpected(current_topic.error());
    }
    auto next_topic = update_glicko2(*current_topic, outcomes);
    if (!next_topic.has_value()) {
      return std::unexpected(next_topic.error());
    }
    auto saved_topic = save_topic_in_tx(*tx, input.principal_id, topic_id, *next_topic);
    if (!saved_topic.has_value()) {
      return std::unexpected(saved_topic.error());
    }
    updated_topics.push_back(std::move(*saved_topic));
  }

  if (input.normalized_score >= 1.0 - 1.0e-9) {
    const std::array<cms::db::PgParam, 2> solved_params{
        cms::db::PgParam::text(input.principal_id),
        cms::db::PgParam::text(input.task_id),
    };
    auto solved = tx->exec_params(
        "INSERT INTO user_solved_tasks (principal_id, task_id) VALUES ($1::uuid, $2)"
        " ON CONFLICT (principal_id, task_id) DO NOTHING",
        solved_params);
    if (!solved.has_value()) {
      return std::unexpected(solved.error());
    }
  }

  if (!input.idempotency_key.empty()) {
    const std::array<cms::db::PgParam, 4> idem_insert{
        cms::db::PgParam::text(caller),
        cms::db::PgParam::text(IDEMPOTENCY_RPC),
        cms::db::PgParam::text(input.idempotency_key),
        cms::db::PgParam::text(fingerprint),
    };
    // Insert-only: cms_bank_app holds SELECT, INSERT, DELETE on idempotency_keys, so ON CONFLICT
    // DO UPDATE is refused with 42501 before the conflict clause can run.
    auto saved_idem = tx->exec_params(
        "INSERT INTO idempotency_keys (caller_service, rpc_name, idempotency_key, response_ref,"
        " expires_at) VALUES ($1, $2, $3, $4, now() + make_interval(hours => $5::int))"
        " ON CONFLICT (caller_service, rpc_name, idempotency_key) DO NOTHING",
        std::array<cms::db::PgParam, 5>{
            idem_insert[0], idem_insert[1], idem_insert[2], idem_insert[3],
            cms::db::PgParam::int32(static_cast<std::int32_t>(IDEMPOTENCY_TTL_HOURS)),
        });
    if (!saved_idem.has_value()) {
      return std::unexpected(saved_idem.error());
    }
    // DO NOTHING reports conflict through the command tag (affected_rows), not the tuple count:
    // a plain INSERT without RETURNING has zero tuples even when it inserted the row.
    if (saved_idem->affected_rows() == 0) {
      return std::unexpected(
          Error::make(ErrorCode::conflict, "idempotency key was claimed by a concurrent outcome"));
    }
  }

  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }

  return RecordMasteryOutcomeResult{
      .updated_overall = std::move(*saved_overall),
      .updated_topics = std::move(updated_topics),
      .replayed = false,
  };
}

auto handle_account_closed(const cms::authz::ActorContext& actor, cms::db::PgPool& pool,
                           std::string_view principal_id) -> Result<void> {
  if (actor.kind == cms::authz::ActorKind::unspecified || actor.principal_id.empty() ||
      !actor.effective_caps.has(cms::authz::Capability::user_write) ||
      (actor.kind != cms::authz::ActorKind::service && actor.kind != cms::authz::ActorKind::admin)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "only service or admin actors with user:write may erase mastery"));
  }
  if (!is_valid_uuid(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  auto conn = pool.acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  if (auto locked = tx->acquire_advisory_xact_lock(principal_lock_key(principal_id));
      !locked.has_value()) {
    return std::unexpected(locked.error());
  }
  const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(principal_id)};
  auto solved_deleted = tx->exec_params(
      "DELETE FROM user_solved_tasks WHERE principal_id = $1::uuid", params);
  if (!solved_deleted.has_value()) {
    return std::unexpected(solved_deleted.error());
  }
  auto topics_deleted = tx->exec_params(
      "DELETE FROM user_topic_ratings WHERE principal_id = $1::uuid", params);
  if (!topics_deleted.has_value()) {
    return std::unexpected(topics_deleted.error());
  }
  auto overall_deleted = tx->exec_params(
      "DELETE FROM user_overall_ratings WHERE principal_id = $1::uuid", params);
  if (!overall_deleted.has_value()) {
    return std::unexpected(overall_deleted.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return {};
}

auto recommend_next_tasks(cms::db::PgPool& pool, const cms::authz::ActorContext& actor,
                          const RecommendTasksRequest& request)
    -> Result<std::vector<RecommendedTask>> {
  if (!is_valid_uuid(request.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (actor.kind == cms::authz::ActorKind::unspecified || actor.principal_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "unauthenticated actor cannot recommend tasks"));
  }
  const bool is_service = actor.kind == cms::authz::ActorKind::service && !actor.service_name.empty();
  if (!is_service && actor.principal_id != request.principal_id) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "principal_id does not match the authenticated actor"));
  }
  if (is_service && actor.principal_id != request.principal_id &&
      !actor.effective_caps.has(cms::authz::Capability::content_read)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "service actor lacks content:read for another principal"));
  }
  const double min_prob =
      request.min_solve_probability > 0.0 ? request.min_solve_probability : FLOW_MIN_PROBABILITY;
  const double max_prob =
      request.max_solve_probability > 0.0 ? request.max_solve_probability : FLOW_MAX_PROBABILITY;
  const std::int32_t limit = request.limit > 0 ? request.limit : 10;

  auto conn = pool.acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto profile = load_mastery_profile_conn(*conn, request.principal_id);
  if (!profile.has_value()) {
    return std::unexpected(profile.error());
  }

  std::vector<std::string> stage_topics;
  std::int32_t min_diff = 800;
  std::int32_t max_diff = 3500;
  if (!request.stage_id.empty()) {
    const std::array<cms::db::PgParam, 2> stage_params{
        cms::db::PgParam::text(request.track_id),
        cms::db::PgParam::text(request.stage_id),
    };
    auto stage_res = conn->exec_params(
        "SELECT topic_ids::text, min_difficulty, max_difficulty FROM track_stages"
        " WHERE id = $2 AND ($1 = '' OR track_id = $1)",
        stage_params);
    if (!stage_res.has_value()) {
      return std::unexpected(stage_res.error());
    }
    if (stage_res->row_count() == 0) {
      return std::unexpected(Error::make(ErrorCode::not_found, "track stage not found"));
    }
    stage_topics = parse_pg_text_array(stage_res->text(0, 0));
    auto parsed_min = parse_int32_exact(stage_res->text(0, 1));
    auto parsed_max = parse_int32_exact(stage_res->text(0, 2));
    if (!parsed_min.has_value()) {
      return std::unexpected(parsed_min.error());
    }
    if (!parsed_max.has_value()) {
      return std::unexpected(parsed_max.error());
    }
    min_diff = *parsed_min;
    max_diff = *parsed_max;
  }

  std::vector<std::string> classrooms = actor.classroom_memberships;
  if (!request.classroom_ids.empty()) {
    std::vector<std::string> narrowed;
    for (const auto& room : request.classroom_ids) {
      if (std::ranges::find(actor.classroom_memberships, room) !=
          actor.classroom_memberships.end()) {
        narrowed.push_back(room);
      }
    }
    classrooms = std::move(narrowed);
  }
  const std::string actor_principal = actor.principal_id;

  const std::array<cms::db::PgParam, 6> params{
      cms::db::PgParam::text(actor_principal),
      cms::db::PgParam::text(encode_pg_text_array(actor.org_memberships)),
      cms::db::PgParam::text(encode_pg_text_array(classrooms)),
      cms::db::PgParam::text(encode_pg_text_array(stage_topics)),
      cms::db::PgParam::int32(min_diff),
      cms::db::PgParam::int32(max_diff),
  };

  auto res = conn->exec_params(
      "WITH latest AS ("
      "  SELECT DISTINCT ON (task_id)"
      "    task_id, task_version, title_en, title_th, difficulty, topic_ids,"
      "    task_kind, ownership_mode, status, certification_outcome, points"
      "  FROM task_revisions"
      "  WHERE status = 'published'"
      "  ORDER BY task_id, task_version DESC"
      ")"
      " SELECT l.task_id, l.task_version, l.title_en, l.title_th, l.difficulty,"
      "        l.topic_ids::text, l.task_kind, l.ownership_mode, l.status,"
      "        l.certification_outcome, l.points"
      " FROM latest l"
      " WHERE l.difficulty BETWEEN $5 AND $6"
      "   AND (cardinality($4::text[]) = 0 OR l.topic_ids && $4::text[])"
      "   AND EXISTS ("
      "     SELECT 1 FROM task_visibility_grants g"
      "     WHERE g.task_id = l.task_id AND g.allow = true AND ("
      "       g.scope_kind = 'public' OR"
      "       (g.scope_kind = 'organization' AND g.scope_id = ANY($2::text[])) OR"
      "       (g.scope_kind = 'classroom' AND g.scope_id = ANY($3::text[])) OR"
      "       (g.scope_kind = 'principal' AND g.scope_id = $1)"
      "     )"
      "   )"
      "   AND NOT EXISTS ("
      "     SELECT 1 FROM task_visibility_grants g"
      "     WHERE g.task_id = l.task_id AND g.allow = false AND ("
      "       g.scope_kind = 'public' OR"
      "       (g.scope_kind = 'organization' AND g.scope_id = ANY($2::text[])) OR"
      "       (g.scope_kind = 'classroom' AND g.scope_id = ANY($3::text[])) OR"
      "       (g.scope_kind = 'principal' AND g.scope_id = $1)"
      "     )"
      "   )"
      " ORDER BY l.difficulty ASC, l.task_id ASC",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }

  std::vector<FlowCandidate> candidates;
  candidates.reserve(static_cast<std::size_t>(res->row_count()));
  for (int row = 0; row < res->row_count(); ++row) {
    auto ver = parse_int32_exact(res->text(row, 1));
    auto diff = parse_int32_exact(res->text(row, 4));
    auto pts = parse_int32_exact(res->text(row, 10));
    if (!ver.has_value()) {
      return std::unexpected(ver.error());
    }
    if (!diff.has_value()) {
      return std::unexpected(diff.error());
    }
    if (!pts.has_value()) {
      return std::unexpected(pts.error());
    }
    candidates.push_back(FlowCandidate{
        .task_id = std::string{res->text(row, 0)},
        .task_version = *ver,
        .title_en = std::string{res->text(row, 2)},
        .title_th = std::string{res->text(row, 3)},
        .difficulty = *diff,
        .topic_ids = parse_pg_text_array(res->text(row, 5)),
        .task_kind = std::string{res->text(row, 6)},
        .ownership_mode = std::string{res->text(row, 7)},
        .status = std::string{res->text(row, 8)},
        .certification_outcome = std::string{res->text(row, 9)},
        .points = *pts,
    });
  }

  return rank_flow_zone_candidates(profile->overall, profile->topics, stage_topics, candidates,
                                   request.solved_task_ids, min_prob, max_prob, limit);
}

}  // namespace cms::bank
