#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <libpq-fe.h>

#include <cms/error.hpp>

namespace cms::db {

/// @brief Redacts password material from keyword/value and URI PostgreSQL DSNs.
/// @param dsn Raw libpq connection string or URI.
/// @return Copy of @p dsn with any password values replaced by `[REDACTED]`.
[[nodiscard]] auto redact_dsn(std::string_view dsn) -> std::string;

/// @brief Validated configuration for a libpq connection pool.
struct PoolConfig {
  std::string dsn;
  std::size_t min_connections{0};
  std::size_t max_connections{0};
  std::int64_t acquire_timeout_ms{0};
  std::int64_t statement_timeout_ms{0};
  std::optional<std::string> application_name{};

  /// @brief Validates every pool setting and reports all missing or malformed keys in one error.
  /// @return Success when every setting is valid, otherwise `ErrorCode::invalid_argument`.
  [[nodiscard]] auto validate() const -> cms::Result<void>;
};

/// @brief One positional parameter bound safely via `PQexecParams`.
struct PgParam {
  bool is_null{false};
  bool is_binary{false};
  Oid type_oid{0};
  std::string text_value;
  std::vector<std::byte> binary_value;

  /// @brief Builds a SQL NULL parameter.
  /// @return Null parameter descriptor.
  [[nodiscard]] static auto null() -> PgParam;

  /// @brief Builds a text-format parameter.
  /// @param value Parameter value copied into owned storage.
  /// @return Text parameter descriptor.
  [[nodiscard]] static auto text(std::string_view value) -> PgParam;

  /// @brief Builds a text-format 32-bit integer parameter.
  /// @param value Integer value.
  /// @return Text parameter descriptor.
  [[nodiscard]] static auto int32(std::int32_t value) -> PgParam;

  /// @brief Builds a text-format 64-bit integer parameter.
  /// @param value Integer value.
  /// @return Text parameter descriptor.
  [[nodiscard]] static auto int64(std::int64_t value) -> PgParam;

  /// @brief Builds a binary-format `bytea` parameter preserving embedded null bytes.
  /// @param bytes Raw byte payload copied into owned storage.
  /// @return Binary `bytea` parameter descriptor.
  [[nodiscard]] static auto binary(std::span<const std::byte> bytes) -> PgParam;
};

/// @brief RAII owner for a libpq `PGresult*`.
class PgResult {
 public:
  PgResult() = default;
  /// @brief Takes ownership of @p raw and releases it with `PQclear`.
  /// @param raw Result pointer returned by libpq, or nullptr.
  explicit PgResult(PGresult* raw) noexcept;

  /// @brief Reports whether this wrapper holds a non-null result handle.
  /// @return True when a result handle is owned.
  [[nodiscard]] auto is_valid() const noexcept -> bool;

  /// @brief Returns the libpq execution status code.
  /// @return `ExecStatusType` for the owned result, or `PGRES_FATAL_ERROR` when empty.
  [[nodiscard]] auto status() const noexcept -> ExecStatusType;

  /// @brief Reports whether the statement completed with `PGRES_COMMAND_OK` or `PGRES_TUPLES_OK`.
  /// @return True on success.
  [[nodiscard]] auto is_ok() const noexcept -> bool;

  /// @brief Returns the server SQLSTATE code when available.
  /// @return Five-character SQLSTATE or empty view.
  [[nodiscard]] auto sqlstate() const noexcept -> std::string_view;

  /// @brief Returns the result error message when available.
  /// @return Diagnostic string view owned by the result handle.
  [[nodiscard]] auto error_message() const noexcept -> std::string_view;

  /// @brief Returns the number of rows in the result set.
  /// @return Row count.
  [[nodiscard]] auto row_count() const noexcept -> int;

  /// @brief Returns the number of columns in the result set.
  /// @return Column count.
  [[nodiscard]] auto column_count() const noexcept -> int;

  /// @brief Finds the column index matching @p column_name.
  /// @param column_name Column name to look up.
  /// @return Zero-based column index, or -1 if absent.
  [[nodiscard]] auto column_index(std::string_view column_name) const -> int;

  /// @brief Reports whether cell (@p row, @p column) is SQL NULL.
  /// @param row Zero-based row index.
  /// @param column Zero-based column index.
  /// @return True if NULL.
  [[nodiscard]] auto is_null(int row, int column) const noexcept -> bool;

  /// @brief Returns the text view for cell (@p row, @p column).
  /// @param row Zero-based row index.
  /// @param column Zero-based column index.
  /// @return String view backed by the owned `PGresult`.
  [[nodiscard]] auto text(int row, int column) const noexcept -> std::string_view;

  /// @brief Decodes a cell containing either binary or PostgreSQL hex-encoded `bytea`.
  /// @param row Zero-based row index.
  /// @param column Zero-based column index.
  /// @return Decoded bytes or an error if the encoding is malformed.
  [[nodiscard]] auto bytea(int row, int column) const -> cms::Result<std::vector<std::byte>>;

  /// @brief Returns the number of rows affected by a DML command.
  /// @return Affected row count, or 0 if not reported.
  [[nodiscard]] auto affected_rows() const -> std::int64_t;

  /// @brief Returns the underlying `PGresult*`.
  /// @return Raw libpq result pointer.
  [[nodiscard]] auto raw() const noexcept -> PGresult*;

 private:
  struct Deleter {
    void operator()(PGresult* result) const noexcept;
  };

  std::unique_ptr<PGresult, Deleter> result_;
};

class PgPool;

/// @brief RAII lease over one libpq connection checked out from a `PgPool`.
class PgConnection {
 public:
  PgConnection() = default;
  ~PgConnection() noexcept;

  PgConnection(const PgConnection&) = delete;
  auto operator=(const PgConnection&) -> PgConnection& = delete;
  PgConnection(PgConnection&& other) noexcept;
  auto operator=(PgConnection&& other) noexcept -> PgConnection&;

  /// @brief Reports whether this lease owns a live `PGconn*`.
  /// @return True when a connection handle is held.
  [[nodiscard]] auto is_valid() const noexcept -> bool;

  /// @brief Reports whether the leased connection is healthy and idle for reuse.
  /// @return True when `CONNECTION_OK`, not marked broken, and transaction state is idle.
  [[nodiscard]] auto is_healthy() const noexcept -> bool;

  /// @brief Marks this connection broken so the pool drops it instead of reusing it.
  void mark_broken() noexcept;

  /// @brief Returns the underlying `PGconn*`.
  /// @return Raw libpq connection pointer.
  [[nodiscard]] auto raw() const noexcept -> PGconn*;

  /// @brief Executes a parameterized SQL statement via `PQexecParams`.
  /// @param sql SQL text using `$1`, `$2`, ... placeholders.
  /// @param params Positional parameter values.
  /// @return Result handle on success, otherwise a mapped `cms::Error`.
  [[nodiscard]] auto exec_params(std::string_view sql, std::span<const PgParam> params)
      -> cms::Result<PgResult>;

  /// @brief Executes a parameterless SQL statement via `PQexecParams`.
  /// @param sql SQL text containing no caller-interpolated values.
  /// @return Result handle on success, otherwise a mapped `cms::Error`.
  [[nodiscard]] auto exec(std::string_view sql) -> cms::Result<PgResult>;

  /// @brief Checks whether the server answers a trivial query.
  /// @return True if `SELECT 1` succeeds.
  [[nodiscard]] auto ping() noexcept -> bool;

 private:
  friend class PgPool;

  struct PoolState;
  struct ConnDeleter {
    void operator()(PGconn* connection) const noexcept;
  };

  PgConnection(std::weak_ptr<PoolState> pool, std::unique_ptr<PGconn, ConnDeleter> connection) noexcept;
  void release() noexcept;

  std::weak_ptr<PoolState> pool_;
  std::unique_ptr<PGconn, ConnDeleter> connection_;
  bool broken_{false};
};

/// @brief Thread-safe bounded RAII pool of libpq connections.
class PgPool {
 public:
  /// @brief Validates @p config and eagerly opens `min_connections`.
  /// @param config Pool settings.
  /// @return Shared pool handle or an error with any DSN password redacted.
  [[nodiscard]] static auto create(const PoolConfig& config) -> cms::Result<std::shared_ptr<PgPool>>;

  ~PgPool() noexcept;

  PgPool(const PgPool&) = delete;
  auto operator=(const PgPool&) -> PgPool& = delete;
  PgPool(PgPool&&) = delete;
  auto operator=(PgPool&&) -> PgPool& = delete;

  /// @brief Checks out a healthy connection, waiting up to `acquire_timeout_ms`.
  /// @return RAII connection lease or an error.
  [[nodiscard]] auto acquire() -> cms::Result<PgConnection>;

  /// @brief Closes all idle connections and rejects future acquisitions.
  void shutdown() noexcept;

  /// @brief Returns the number of idle connections currently queued.
  /// @return Idle connection count.
  [[nodiscard]] auto idle_count() const -> std::size_t;

  /// @brief Returns the number of connections currently leased out.
  /// @return Active connection count.
  [[nodiscard]] auto active_count() const -> std::size_t;

  /// @brief Returns the total number of live pooled connections (idle + active).
  /// @return Total connection count.
  [[nodiscard]] auto total_count() const -> std::size_t;

  /// @brief Returns the validated configuration used to construct this pool.
  /// @return Const reference to the stored configuration.
  [[nodiscard]] auto config() const noexcept -> const PoolConfig&;

 private:
  using PoolState = PgConnection::PoolState;

  explicit PgPool(std::shared_ptr<PoolState> state) noexcept;
  [[nodiscard]] auto open_connection() const -> cms::Result<std::unique_ptr<PGconn, PgConnection::ConnDeleter>>;

  std::shared_ptr<PoolState> state_;
};

/// @brief RAII transaction guard that rolls back automatically unless committed.
class PgTransaction {
 public:
  /// @brief Begins a PostgreSQL transaction on @p connection.
  /// @param connection Leased connection used for the transaction lifetime.
  /// @return Active transaction guard or an error.
  [[nodiscard]] static auto begin(PgConnection& connection) -> cms::Result<PgTransaction>;

  ~PgTransaction() noexcept;

  PgTransaction(const PgTransaction&) = delete;
  auto operator=(const PgTransaction&) -> PgTransaction& = delete;
  PgTransaction(PgTransaction&& other) noexcept;
  auto operator=(PgTransaction&& other) noexcept -> PgTransaction&;

  /// @brief Reports whether the transaction has neither committed nor rolled back.
  /// @return True while open.
  [[nodiscard]] auto is_active() const noexcept -> bool;

  /// @brief Returns the underlying connection lease.
  /// @return Mutable reference to the connection.
  [[nodiscard]] auto connection() noexcept -> PgConnection&;

  /// @brief Executes a parameterized SQL statement inside this transaction.
  /// @param sql SQL text with `$1`, `$2`, ... placeholders.
  /// @param params Positional parameter values.
  /// @return Result handle or an error.
  [[nodiscard]] auto exec_params(std::string_view sql, std::span<const PgParam> params)
      -> cms::Result<PgResult>;

  /// @brief Acquires a transaction-scoped advisory lock (`pg_advisory_xact_lock`).
  /// @param key Signed 64-bit advisory lock key.
  /// @return Success when acquired, otherwise an error.
  [[nodiscard]] auto acquire_advisory_xact_lock(std::int64_t key) -> cms::Result<void>;

  /// @brief Commits the transaction.
  /// @return Success when PostgreSQL acknowledges `COMMIT`, otherwise an error.
  [[nodiscard]] auto commit() -> cms::Result<void>;

  /// @brief Explicitly rolls back the transaction.
  /// @return Success when PostgreSQL acknowledges `ROLLBACK`, otherwise an error.
  [[nodiscard]] auto rollback() -> cms::Result<void>;

 private:
  explicit PgTransaction(PgConnection* connection) noexcept;
  void rollback_silent() noexcept;

  PgConnection* connection_{nullptr};
  bool active_{false};
};

}  // namespace cms::db
