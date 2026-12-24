-- obs-apm retention enforcement (backend-spec section 8, ADR 0084):
-- logs 14 days, traces 14 days, metrics 30 days. Applied by the signoz-retention one-shot service.
ALTER TABLE IF EXISTS signoz_logs.logs_v2
  MODIFY TTL toDateTime(toUInt64(timestamp) / 1000000000) + INTERVAL 14 DAY;

ALTER TABLE IF EXISTS signoz_traces.signoz_index_v3
  MODIFY TTL toDateTime(toUInt64(timestamp) / 1000000000) + INTERVAL 14 DAY;

ALTER TABLE IF EXISTS signoz_traces.distributed_traces_v3
  MODIFY TTL toDateTime(toUInt64(timestamp) / 1000000000) + INTERVAL 14 DAY;

ALTER TABLE IF EXISTS signoz_metrics.samples_v4
  MODIFY TTL toDateTime(toUInt64(unix_milli) / 1000) + INTERVAL 30 DAY;

ALTER TABLE IF EXISTS signoz_metrics.time_series_v4
  MODIFY TTL toDateTime(toUInt64(unix_milli) / 1000) + INTERVAL 30 DAY;
