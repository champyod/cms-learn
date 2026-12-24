#!/usr/bin/env bash
# Apply ClickHouse TTL retention (14d logs/traces, 30d metrics) and then verify every expected table
# exists in system.tables with the right TTL. ALTER TABLE IF EXISTS alone is a no-op when the schema
# migrator has not created the tables, so a missing or wrong TTL fails this job loudly.
set -euo pipefail

CLICKHOUSE_CLIENT="${CLICKHOUSE_CLIENT:-clickhouse-client}"
CLICKHOUSE_HOST="${CLICKHOUSE_HOST:-clickhouse}"
CLICKHOUSE_USER="${CLICKHOUSE_USER:-signoz}"
CLICKHOUSE_PASSWORD_FILE="${CLICKHOUSE_PASSWORD_FILE:-/run/secrets/clickhouse_password}"
RETENTION_SQL="${RETENTION_SQL:-/etc/cms-learn/retention.sql}"

fail() { printf 'retention FAILED: %s\n' "$*" >&2; exit 1; }
log() { printf '%s retention: %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*"; }

[ -r "$RETENTION_SQL" ] || fail "retention SQL is not readable at ${RETENTION_SQL}"
[ -r "$CLICKHOUSE_PASSWORD_FILE" ] || fail "ClickHouse password file is not readable"

export CLICKHOUSE_HOST CLICKHOUSE_USER
export CLICKHOUSE_PASSWORD="$(cat "$CLICKHOUSE_PASSWORD_FILE")"

"$CLICKHOUSE_CLIENT" --multiquery --queries-file "$RETENTION_SQL"
log "retention.sql applied"

verify_ttl() {
  local database="$1" table="$2" days="$3" exists ddl
  exists="$("$CLICKHOUSE_CLIENT" --query "SELECT count() FROM system.tables WHERE database='${database}' AND name='${table}'")"
  [ "$exists" = "1" ] || fail "table ${database}.${table} is missing from system.tables"
  ddl="$("$CLICKHOUSE_CLIENT" --query "SHOW CREATE TABLE ${database}.${table}")"
  if ! printf '%s' "$ddl" | grep -Eq "TTL .*INTERVAL ${days} DAY|TTL .*toIntervalDay\(${days}\)"; then
    fail "table ${database}.${table} does not have the ${days}d TTL"
  fi
  log "verified ${database}.${table} TTL ${days}d"
}

verify_ttl signoz_logs logs_v2 14
verify_ttl signoz_traces signoz_index_v3 14
verify_ttl signoz_traces distributed_traces_v3 14
verify_ttl signoz_metrics samples_v4 30
verify_ttl signoz_metrics time_series_v4 30

log "all retention tables verified in system.tables"
