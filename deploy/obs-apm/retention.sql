-- obs-apm retention enforcement (backend-spec section 8, ADR 0084):
-- logs 14 days, traces 14 days, metrics 30 days. Applied by the signoz-retention one-shot service.
-- ClickHouse ALTER TABLE has no IF EXISTS; the schema migrator creates these tables and
-- apply-retention.sh verifies each exists with the expected TTL afterwards.
ALTER TABLE signoz_logs.logs_v2
  MODIFY TTL toDateTime(toUInt64(timestamp) / 1000000000) + INTERVAL 14 DAY;

ALTER TABLE signoz_traces.signoz_index_v3
  MODIFY TTL toDateTime(toUInt64(timestamp) / 1000000000) + INTERVAL 14 DAY;

ALTER TABLE signoz_metrics.samples_v4
  MODIFY TTL toDateTime(toUInt64(unix_milli) / 1000) + INTERVAL 30 DAY;

ALTER TABLE signoz_metrics.time_series_v4
  MODIFY TTL toDateTime(toUInt64(unix_milli) / 1000) + INTERVAL 30 DAY;
