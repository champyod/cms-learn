#include <cms/db/pg_pool.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <limits>
#include <sstream>
#include <utility>

namespace cms::db {

namespace {

constexpr Oid BYTEA_OID = 17;

[[nodiscard]] auto is_blank(std::string_view text) noexcept -> bool {
  return std::all_of(text.begin(), text.end(), [](unsigned char ch) {
    return std::isspace(ch) != 0;
  });
}

[[nodiscard]] auto has_control_chars(std::string_view text) noexcept -> bool {
  return std::any_of(text.begin(), text.end(), [](unsigned char ch) {
    return ch < 0x20U || ch == 0x7fU;
  });
}

[[nodiscard]] auto map_sqlstate(std::string_view state) noexcept -> cms::ErrorCode {
  if (state == "42501") {
    return cms::ErrorCode::permission_denied;
  }
  if (state.starts_with("23")) {
    return cms::ErrorCode::conflict;
  }
  if (state.starts_with("22")) {
    return cms::ErrorCode::invalid_argument;
  }
  if (state == "08000" || state == "08001" || state == "08003" || state == "08004" ||
      state == "08006" || state == "57P01" || state == "57P02" || state == "57P03" ||
      state == "53300" || state == "55P03" || state == "57014") {
    return cms::ErrorCode::unavailable;
  }
  return cms::ErrorCode::internal;
}

[[nodiscard]] auto hex_nibble(char ch) noexcept -> int {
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
}

[[nodiscard]] auto redact_uri_password(std::string_view dsn) -> std::string {
  const auto scheme_end = dsn.find("://");
  if (scheme_end == std::string_view::npos) {
    return std::string(dsn);
  }
  const auto authority_start = scheme_end + 3;
  const auto authority_end = dsn.find_first_of("/?#", authority_start);
  const auto authority = dsn.substr(
      authority_start,
      authority_end == std::string_view::npos ? std::string_view::npos : authority_end - authority_start);
  const auto at_pos = authority.rfind('@');
  if (at_pos == std::string_view::npos) {
    return std::string(dsn);
  }
  const auto userinfo = authority.substr(0, at_pos);
  const auto colon_pos = userinfo.find(':');
  if (colon_pos == std::string_view::npos) {
    return std::string(dsn);
  }
  std::string out;
  out.reserve(dsn.size() + 16);
  out.append(dsn.substr(0, authority_start + colon_pos + 1));
  out.append("[REDACTED]");
  out.append(dsn.substr(authority_start + at_pos));
  return out;
}

[[nodiscard]] auto is_key_boundary(std::string_view text, std::size_t pos) noexcept -> bool {
  if (pos == 0) {
    return true;
  }
  const auto prev = static_cast<unsigned char>(text[pos - 1]);
  return std::isspace(prev) != 0 || prev == '?' || prev == '&' || prev == ';';
}

[[nodiscard]] auto redact_keyword_password(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  std::size_t cursor = 0;
  while (cursor < text.size()) {
    std::size_t key_len = 0;
    if (is_key_boundary(text, cursor)) {
      const std::string_view remaining = text.substr(cursor);
      constexpr std::string_view KEY_SSL_PW = "sslpassword";
      constexpr std::string_view KEY_PW = "password";
      if (remaining.size() >= KEY_SSL_PW.size() + 1 &&
          std::equal(KEY_SSL_PW.begin(), KEY_SSL_PW.end(), remaining.begin(),
                     [](char expected, char actual) {
                       return expected == std::tolower(static_cast<unsigned char>(actual));
                     })) {
        key_len = KEY_SSL_PW.size();
      } else if (remaining.size() >= KEY_PW.size() + 1 &&
                 std::equal(KEY_PW.begin(), KEY_PW.end(), remaining.begin(),
                            [](char expected, char actual) {
                              return expected == std::tolower(static_cast<unsigned char>(actual));
                            })) {
        key_len = KEY_PW.size();
      }
    }
    if (key_len == 0) {
      out.push_back(text[cursor]);
      ++cursor;
      continue;
    }

    std::size_t eq_pos = cursor + key_len;
    while (eq_pos < text.size() && std::isspace(static_cast<unsigned char>(text[eq_pos])) != 0) {
      ++eq_pos;
    }
    if (eq_pos >= text.size() || text[eq_pos] != '=') {
      out.push_back(text[cursor]);
      ++cursor;
      continue;
    }

    out.append(text.substr(cursor, (eq_pos + 1) - cursor));
    std::size_t val_pos = eq_pos + 1;
    while (val_pos < text.size() && std::isspace(static_cast<unsigned char>(text[val_pos])) != 0) {
      out.push_back(text[val_pos]);
      ++val_pos;
    }

    out.append("[REDACTED]");
    if (val_pos < text.size() && text[val_pos] == '\'') {
      ++val_pos;
      while (val_pos < text.size()) {
        if (text[val_pos] == '\\' && val_pos + 1 < text.size()) {
          val_pos += 2;
          continue;
        }
        if (text[val_pos] == '\'') {
          if (val_pos + 1 < text.size() && text[val_pos + 1] == '\'') {
            val_pos += 2;
            continue;
          }
          ++val_pos;
          break;
        }
        ++val_pos;
      }
    } else {
      while (val_pos < text.size() &&
             std::isspace(static_cast<unsigned char>(text[val_pos])) == 0 &&
             text[val_pos] != '&') {
        ++val_pos;
      }
    }
    cursor = val_pos;
  }
  return out;
}

[[nodiscard]] auto connection_error(PGconn* conn, std::string_view context, std::string_view dsn) -> cms::Error {
  const char* raw_msg = conn != nullptr ? PQerrorMessage(conn) : "null PGconn";
  const std::string sanitized_msg = redact_dsn(raw_msg != nullptr ? raw_msg : "connection failure");
  return cms::Error::make(
      cms::ErrorCode::unavailable,
      std::string(context) + " (" + redact_dsn(dsn) + "): " + sanitized_msg);
}

[[nodiscard]] auto is_connection_fatal(PGconn* conn) noexcept -> bool {
  return conn == nullptr || PQstatus(conn) != CONNECTION_OK;
}

[[nodiscard]] auto has_dsn_param(std::string_view dsn, std::string_view key) noexcept -> bool {
  std::size_t cursor = 0;
  while (cursor < dsn.size()) {
    if (is_key_boundary(dsn, cursor) && dsn.size() - cursor > key.size() &&
        std::equal(key.begin(), key.end(), dsn.begin() + static_cast<std::ptrdiff_t>(cursor),
                   [](char expected, char actual) {
                     return expected == std::tolower(static_cast<unsigned char>(actual));
                   })) {
      std::size_t pos = cursor + key.size();
      while (pos < dsn.size() && std::isspace(static_cast<unsigned char>(dsn[pos])) != 0) {
        ++pos;
      }
      if (pos < dsn.size() && dsn[pos] == '=') {
        return true;
      }
    }
    ++cursor;
  }
  return false;
}

[[nodiscard]] auto with_connect_timeout(std::string_view dsn, std::int64_t acquire_timeout_ms)
    -> std::string {
  if (has_dsn_param(dsn, "connect_timeout")) {
    return std::string(dsn);
  }
  const std::int64_t seconds = std::max<std::int64_t>(1, (acquire_timeout_ms + 999) / 1000);
  const std::string param = "connect_timeout=" + std::to_string(seconds);
  if (dsn.find("://") != std::string_view::npos) {
    const char sep = dsn.find('?') == std::string_view::npos ? '?' : '&';
    return std::string(dsn) + sep + param;
  }
  return std::string(dsn) + " " + param;
}

}  // namespace

struct PgConnection::PoolState {
  PoolConfig config;
  std::mutex mutex;
  std::condition_variable available;
  std::deque<std::unique_ptr<PGconn, ConnDeleter>> idle;
  std::size_t active{0};
  bool closed{false};
};

auto redact_dsn(std::string_view dsn) -> std::string {
  return redact_keyword_password(redact_uri_password(dsn));
}

auto PoolConfig::validate() const -> cms::Result<void> {
  std::vector<std::string> problems;
  if (dsn.empty() || is_blank(dsn)) {
    problems.emplace_back("dsn is missing or empty");
  }
  if (min_connections == 0) {
    problems.emplace_back("min_connections must be greater than 0");
  }
  if (max_connections == 0) {
    problems.emplace_back("max_connections must be greater than 0");
  } else if (max_connections < min_connections) {
    problems.emplace_back("max_connections must be greater than or equal to min_connections");
  }
  if (acquire_timeout_ms <= 0) {
    problems.emplace_back("acquire_timeout_ms must be greater than 0");
  }
  if (statement_timeout_ms <= 0) {
    problems.emplace_back("statement_timeout_ms must be greater than 0");
  }
  if (application_name.has_value()) {
    if (application_name->empty() || is_blank(*application_name) ||
        has_control_chars(*application_name)) {
      problems.emplace_back("application_name must be non-empty without control characters");
    }
  }
  if (!problems.empty()) {
    std::ostringstream out;
    out << "invalid PoolConfig: ";
    for (std::size_t i = 0; i < problems.size(); ++i) {
      if (i > 0) {
        out << "; ";
      }
      out << problems[i];
    }
    return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument, out.str()));
  }
  return {};
}

auto PgParam::null() -> PgParam {
  return PgParam{.is_null = true, .is_binary = false, .type_oid = 0, .text_value = {}, .binary_value = {}};
}

auto PgParam::text(std::string_view value) -> PgParam {
  return PgParam{
      .is_null = false,
      .is_binary = false,
      .type_oid = 0,
      .text_value = std::string(value),
      .binary_value = {},
  };
}

auto PgParam::int32(std::int32_t value) -> PgParam {
  return text(std::to_string(value));
}

auto PgParam::int64(std::int64_t value) -> PgParam {
  return text(std::to_string(value));
}

auto PgParam::binary(std::span<const std::byte> bytes) -> PgParam {
  return PgParam{
      .is_null = false,
      .is_binary = true,
      .type_oid = BYTEA_OID,
      .text_value = {},
      .binary_value = std::vector<std::byte>(bytes.begin(), bytes.end()),
  };
}

void PgResult::Deleter::operator()(PGresult* result) const noexcept {
  if (result != nullptr) {
    PQclear(result);
  }
}

PgResult::PgResult(PGresult* raw) noexcept : result_(raw) {}

auto PgResult::is_valid() const noexcept -> bool {
  return result_ != nullptr;
}

auto PgResult::status() const noexcept -> ExecStatusType {
  return result_ != nullptr ? PQresultStatus(result_.get()) : PGRES_FATAL_ERROR;
}

auto PgResult::is_ok() const noexcept -> bool {
  const ExecStatusType code = status();
  return code == PGRES_COMMAND_OK || code == PGRES_TUPLES_OK;
}

auto PgResult::sqlstate() const noexcept -> std::string_view {
  if (result_ == nullptr) {
    return {};
  }
  const char* state = PQresultErrorField(result_.get(), PG_DIAG_SQLSTATE);
  return state != nullptr ? std::string_view(state) : std::string_view{};
}

auto PgResult::error_message() const noexcept -> std::string_view {
  if (result_ == nullptr) {
    return "null PGresult";
  }
  const char* msg = PQresultErrorMessage(result_.get());
  return msg != nullptr ? std::string_view(msg) : std::string_view{};
}

auto PgResult::row_count() const noexcept -> int {
  return result_ != nullptr ? PQntuples(result_.get()) : 0;
}

auto PgResult::column_count() const noexcept -> int {
  return result_ != nullptr ? PQnfields(result_.get()) : 0;
}

auto PgResult::column_index(std::string_view column_name) const -> int {
  if (result_ == nullptr) {
    return -1;
  }
  const std::string owned(column_name);
  return PQfnumber(result_.get(), owned.c_str());
}

auto PgResult::is_null(int row, int column) const noexcept -> bool {
  return result_ == nullptr || PQgetisnull(result_.get(), row, column) != 0;
}

auto PgResult::text(int row, int column) const noexcept -> std::string_view {
  if (result_ == nullptr || PQgetisnull(result_.get(), row, column) != 0) {
    return {};
  }
  const char* data = PQgetvalue(result_.get(), row, column);
  const int length = PQgetlength(result_.get(), row, column);
  if (data == nullptr || length <= 0) {
    return {};
  }
  return {data, static_cast<std::size_t>(length)};
}

auto PgResult::bytea(int row, int column) const -> cms::Result<std::vector<std::byte>> {
  if (result_ == nullptr || PQgetisnull(result_.get(), row, column) != 0) {
    return std::vector<std::byte>{};
  }
  const char* raw_data = PQgetvalue(result_.get(), row, column);
  const int raw_len = PQgetlength(result_.get(), row, column);
  if (raw_data == nullptr || raw_len < 0) {
    return std::unexpected(cms::Error::make(cms::ErrorCode::internal, "invalid bytea result cell"));
  }
  if (PQfformat(result_.get(), column) == 1) {
    const auto* bytes = reinterpret_cast<const std::byte*>(raw_data);
    return std::vector<std::byte>(bytes, bytes + raw_len);
  }
  const std::string_view encoded(raw_data, static_cast<std::size_t>(raw_len));
  if (!encoded.starts_with("\\x")) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::internal, "expected PostgreSQL hex bytea output"));
  }
  const std::string_view hex = encoded.substr(2);
  if ((hex.size() % 2U) != 0U) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::internal, "malformed odd-length hex bytea output"));
  }
  std::vector<std::byte> decoded;
  decoded.reserve(hex.size() / 2U);
  for (std::size_t i = 0; i < hex.size(); i += 2U) {
    const int high = hex_nibble(hex[i]);
    const int low = hex_nibble(hex[i + 1U]);
    if (high < 0 || low < 0) {
      return std::unexpected(
          cms::Error::make(cms::ErrorCode::internal, "invalid hex digit in bytea output"));
    }
    decoded.push_back(
        static_cast<std::byte>((static_cast<unsigned int>(high) << 4U) |
                               static_cast<unsigned int>(low)));
  }
  return decoded;
}

auto PgResult::affected_rows() const -> std::int64_t {
  if (result_ == nullptr) {
    return 0;
  }
  const char* text_count = PQcmdTuples(result_.get());
  if (text_count == nullptr || *text_count == '\0') {
    return 0;
  }
  const std::string_view view(text_count);
  std::int64_t parsed = 0;
  const auto [ptr, ec] = std::from_chars(view.data(), view.data() + view.size(), parsed);
  if (ec != std::errc{} || ptr != view.data() + view.size()) {
    return 0;
  }
  return parsed;
}

auto PgResult::raw() const noexcept -> PGresult* {
  return result_.get();
}

void PgConnection::ConnDeleter::operator()(PGconn* connection) const noexcept {
  if (connection != nullptr) {
    PQfinish(connection);
  }
}

PgConnection::PgConnection(std::weak_ptr<PoolState> pool,
                           std::unique_ptr<PGconn, ConnDeleter> connection) noexcept
    : pool_(std::move(pool)), connection_(std::move(connection)) {}

PgConnection::PgConnection(PgConnection&& other) noexcept
    : pool_(std::move(other.pool_)),
      connection_(std::move(other.connection_)),
      broken_(other.broken_) {
  other.broken_ = false;
}

auto PgConnection::operator=(PgConnection&& other) noexcept -> PgConnection& {
  if (this != &other) {
    release();
    pool_ = std::move(other.pool_);
    connection_ = std::move(other.connection_);
    broken_ = other.broken_;
    other.broken_ = false;
  }
  return *this;
}

PgConnection::~PgConnection() noexcept {
  release();
}

void PgConnection::release() noexcept {
  if (connection_ == nullptr) {
    return;
  }
  const bool reusable = is_healthy();
  auto pool = pool_.lock();
  pool_.reset();
  if (!pool) {
    connection_.reset();
    broken_ = false;
    return;
  }
  std::unique_ptr<PGconn, ConnDeleter> to_close;
  {
    const std::lock_guard<std::mutex> lock(pool->mutex);
    if (pool->active > 0) {
      --pool->active;
    }
    if (reusable && !pool->closed) {
      pool->idle.push_back(std::move(connection_));
    } else {
      to_close = std::move(connection_);
    }
  }
  broken_ = false;
  pool->available.notify_one();
  to_close.reset();
}

auto PgConnection::is_valid() const noexcept -> bool {
  return connection_ != nullptr;
}

auto PgConnection::is_healthy() const noexcept -> bool {
  if (connection_ == nullptr || broken_) {
    return false;
  }
  if (PQstatus(connection_.get()) != CONNECTION_OK) {
    return false;
  }
  return PQtransactionStatus(connection_.get()) == PQTRANS_IDLE;
}

void PgConnection::mark_broken() noexcept {
  broken_ = true;
}

auto PgConnection::raw() const noexcept -> PGconn* {
  return connection_.get();
}

auto PgConnection::exec_params(std::string_view sql, std::span<const PgParam> params)
    -> cms::Result<PgResult> {
  if (connection_ == nullptr) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "cannot execute on empty PgConnection"));
  }
  if (sql.empty()) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "SQL statement must not be empty"));
  }
  if (params.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "too many SQL parameters"));
  }

  std::vector<Oid> param_types;
  std::vector<const char*> param_values;
  std::vector<int> param_lengths;
  std::vector<int> param_formats;
  param_types.reserve(params.size());
  param_values.reserve(params.size());
  param_lengths.reserve(params.size());
  param_formats.reserve(params.size());

  static const char EMPTY_BYTE = '\0';
  for (const auto& param : params) {
    param_types.push_back(param.type_oid);
    if (param.is_null) {
      param_values.push_back(nullptr);
      param_lengths.push_back(0);
      param_formats.push_back(0);
    } else if (param.is_binary) {
      if (param.binary_value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return std::unexpected(
            cms::Error::make(cms::ErrorCode::invalid_argument, "binary parameter exceeds libpq limit"));
      }
      param_values.push_back(
          param.binary_value.empty()
              ? &EMPTY_BYTE
              : reinterpret_cast<const char*>(param.binary_value.data()));
      param_lengths.push_back(static_cast<int>(param.binary_value.size()));
      param_formats.push_back(1);
    } else {
      param_values.push_back(param.text_value.c_str());
      param_lengths.push_back(static_cast<int>(param.text_value.size()));
      param_formats.push_back(0);
    }
  }

  const std::string owned_sql(sql);
  PgResult result(PQexecParams(
      connection_.get(),
      owned_sql.c_str(),
      static_cast<int>(params.size()),
      params.empty() ? nullptr : param_types.data(),
      params.empty() ? nullptr : param_values.data(),
      params.empty() ? nullptr : param_lengths.data(),
      params.empty() ? nullptr : param_formats.data(),
      0));
  if (!result.is_ok()) {
    const std::string_view state = result.sqlstate();
    if (is_connection_fatal(connection_.get())) {
      broken_ = true;
    }
    const std::string diag = redact_dsn(result.error_message());
    return std::unexpected(cms::Error::make(
        map_sqlstate(state),
        state.empty() ? diag : ("SQLSTATE " + std::string(state) + ": " + diag)));
  }
  return result;
}

auto PgConnection::exec(std::string_view sql) -> cms::Result<PgResult> {
  return exec_params(sql, {});
}

auto PgConnection::ping() noexcept -> bool {
  if (connection_ == nullptr || broken_ || PQstatus(connection_.get()) != CONNECTION_OK) {
    return false;
  }
  PgResult result(PQexecParams(connection_.get(), "SELECT 1", 0, nullptr, nullptr, nullptr, nullptr, 0));
  if (!result.is_ok()) {
    if (is_connection_fatal(connection_.get())) {
      broken_ = true;
    }
    return false;
  }
  return true;
}

PgPool::PgPool(std::shared_ptr<PoolState> state) noexcept : state_(std::move(state)) {}

PgPool::~PgPool() noexcept {
  shutdown();
}

auto PgPool::open_connection() const
    -> cms::Result<std::unique_ptr<PGconn, PgConnection::ConnDeleter>> {
  const std::string effective_dsn =
      with_connect_timeout(state_->config.dsn, state_->config.acquire_timeout_ms);
  std::unique_ptr<PGconn, PgConnection::ConnDeleter> conn(PQconnectdb(effective_dsn.c_str()));
  if (conn == nullptr || PQstatus(conn.get()) != CONNECTION_OK) {
    return std::unexpected(
        connection_error(conn.get(), "failed to connect to PostgreSQL", state_->config.dsn));
  }

  const std::string timeout_sql =
      "SET statement_timeout = " + std::to_string(state_->config.statement_timeout_ms);
  PgResult timeout_res(
      PQexecParams(conn.get(), timeout_sql.c_str(), 0, nullptr, nullptr, nullptr, nullptr, 0));
  if (!timeout_res.is_ok()) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::internal,
        "failed to set statement_timeout: " + redact_dsn(timeout_res.error_message())));
  }

  if (state_->config.application_name.has_value()) {
    const char* app_value = state_->config.application_name->c_str();
    const char* values[1] = {app_value};
    PgResult app_res(PQexecParams(
        conn.get(),
        "SELECT set_config('application_name', $1, false)",
        1,
        nullptr,
        values,
        nullptr,
        nullptr,
        0));
    if (!app_res.is_ok()) {
      return std::unexpected(cms::Error::make(
          cms::ErrorCode::internal,
          "failed to set application_name: " + redact_dsn(app_res.error_message())));
    }
  }
  return conn;
}

auto PgPool::create(const PoolConfig& config) -> cms::Result<std::shared_ptr<PgPool>> {
  if (auto valid = config.validate(); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto state = std::make_shared<PoolState>();
  state->config = config;
  std::shared_ptr<PgPool> pool(new PgPool(std::move(state)));
  for (std::size_t i = 0; i < config.min_connections; ++i) {
    auto conn = pool->open_connection();
    if (!conn.has_value()) {
      pool->shutdown();
      return std::unexpected(conn.error());
    }
    const std::lock_guard<std::mutex> lock(pool->state_->mutex);
    pool->state_->idle.push_back(std::move(*conn));
  }
  return pool;
}

auto PgPool::acquire() -> cms::Result<PgConnection> {
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(state_->config.acquire_timeout_ms);
  while (true) {
    std::unique_ptr<PGconn, PgConnection::ConnDeleter> candidate;
    bool should_open = false;
    {
      std::unique_lock<std::mutex> lock(state_->mutex);
      while (true) {
        if (state_->closed) {
          return std::unexpected(
              cms::Error::make(cms::ErrorCode::unavailable, "PgPool is closed"));
        }
        if (!state_->idle.empty()) {
          candidate = std::move(state_->idle.front());
          state_->idle.pop_front();
          ++state_->active;
          break;
        }
        if (state_->active < state_->config.max_connections) {
          ++state_->active;
          should_open = true;
          break;
        }
        if (state_->available.wait_until(lock, deadline) == std::cv_status::timeout) {
          return std::unexpected(cms::Error::make(
              cms::ErrorCode::unavailable,
              "timed out waiting for a PostgreSQL connection from PgPool"));
        }
      }
    }

    if (should_open) {
      auto opened = open_connection();
      if (!opened.has_value()) {
        {
          const std::lock_guard<std::mutex> lock(state_->mutex);
          if (state_->active > 0) {
            --state_->active;
          }
        }
        state_->available.notify_one();
        return std::unexpected(opened.error());
      }
      return PgConnection(state_, std::move(*opened));
    }

    const bool healthy = candidate != nullptr &&
                         PQstatus(candidate.get()) == CONNECTION_OK &&
                         PQtransactionStatus(candidate.get()) == PQTRANS_IDLE;
    if (healthy) {
      return PgConnection(state_, std::move(candidate));
    }
    candidate.reset();
    {
      const std::lock_guard<std::mutex> lock(state_->mutex);
      if (state_->active > 0) {
        --state_->active;
      }
    }
    state_->available.notify_one();
  }
}

void PgPool::shutdown() noexcept {
  std::deque<std::unique_ptr<PGconn, PgConnection::ConnDeleter>> to_close;
  {
    const std::lock_guard<std::mutex> lock(state_->mutex);
    state_->closed = true;
    to_close.swap(state_->idle);
  }
  state_->available.notify_all();
  to_close.clear();
}

auto PgPool::idle_count() const -> std::size_t {
  const std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->idle.size();
}

auto PgPool::active_count() const -> std::size_t {
  const std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->active;
}

auto PgPool::total_count() const -> std::size_t {
  const std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->idle.size() + state_->active;
}

auto PgPool::config() const noexcept -> const PoolConfig& {
  return state_->config;
}

PgTransaction::PgTransaction(PgConnection* connection) noexcept
    : connection_(connection), active_(true) {}

PgTransaction::PgTransaction(PgTransaction&& other) noexcept
    : connection_(other.connection_), active_(other.active_) {
  other.connection_ = nullptr;
  other.active_ = false;
}

auto PgTransaction::operator=(PgTransaction&& other) noexcept -> PgTransaction& {
  if (this != &other) {
    rollback_silent();
    connection_ = other.connection_;
    active_ = other.active_;
    other.connection_ = nullptr;
    other.active_ = false;
  }
  return *this;
}

PgTransaction::~PgTransaction() noexcept {
  rollback_silent();
}

void PgTransaction::rollback_silent() noexcept {
  if (!active_ || connection_ == nullptr) {
    return;
  }
  active_ = false;
  if (!connection_->is_valid()) {
    return;
  }
  PgResult res(PQexecParams(connection_->raw(), "ROLLBACK", 0, nullptr, nullptr, nullptr, nullptr, 0));
  if (!res.is_ok()) {
    connection_->mark_broken();
  }
}

auto PgTransaction::begin(PgConnection& connection) -> cms::Result<PgTransaction> {
  if (!connection.is_valid()) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "cannot begin transaction on empty connection"));
  }
  auto res = connection.exec("BEGIN");
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return PgTransaction(&connection);
}

auto PgTransaction::is_active() const noexcept -> bool {
  return active_;
}

auto PgTransaction::connection() noexcept -> PgConnection& {
  return *connection_;
}

auto PgTransaction::exec_params(std::string_view sql, std::span<const PgParam> params)
    -> cms::Result<PgResult> {
  if (!active_ || connection_ == nullptr) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "PgTransaction is no longer active"));
  }
  return connection_->exec_params(sql, params);
}

auto PgTransaction::acquire_advisory_xact_lock(std::int64_t key) -> cms::Result<void> {
  const PgParam params[1] = {PgParam::int64(key)};
  auto res = exec_params("SELECT pg_advisory_xact_lock($1::bigint)", params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return {};
}

auto PgTransaction::commit() -> cms::Result<void> {
  if (!active_ || connection_ == nullptr) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "PgTransaction is no longer active"));
  }
  active_ = false;
  auto res = connection_->exec("COMMIT");
  if (!res.has_value()) {
    connection_->mark_broken();
    return std::unexpected(res.error());
  }
  return {};
}

auto PgTransaction::rollback() -> cms::Result<void> {
  if (!active_ || connection_ == nullptr) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "PgTransaction is no longer active"));
  }
  active_ = false;
  auto res = connection_->exec("ROLLBACK");
  if (!res.has_value()) {
    connection_->mark_broken();
    return std::unexpected(res.error());
  }
  return {};
}

}  // namespace cms::db
