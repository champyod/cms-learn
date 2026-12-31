# 0077 `sqlpp23`, `dbmate`, `squawk`, Garage S3, and Valkey data layer

Status: accepted · partially superseded by 0088

## Context

Sharing one logical database across domains made least-privilege enforcement brittle, while raw
untyped SQL strings invited drift between schema migrations and C++ queries. Large immutable blobs
(task archives, submissions, generator artefacts) do not belong inside PostgreSQL WAL.

## Decision

Run one **PostgreSQL 15+** cluster hosting six isolated logical databases (`cms_auth`, `cms_control`,
`cms_bank`, `cms_classroom`, `cms_submission`, `cms_generator`) with separate migrator roles
(`cms_<svc>_migrator`), DML-only app roles (`cms_<svc>_app`), explicit per-table grants (zero
blanket `ALTER DEFAULT PRIVILEGES ... GRANT DML`), per-role `CONNECTION LIMIT` / timeout guards,
and zero cross-database foreign keys.

- Write service queries with `sqlpp23` over `libpq`, keeping a parameterized `libpq` escape hatch for
  statements outside `sqlpp23` coverage.
- Manage forward SQL migrations per service with `dbmate` (MIT), lint every migration with `squawk`
  for lock hazards, enforce CI synchronization of `schema.sql` and generated `sqlpp23` headers, and run
  scheduled live schema drift checks.
- Store immutable content-addressed archives, submissions, and artefacts in **Garage S3**
  (**AGPL-3.0**, operated strictly as an unmodified standalone container over S3 HTTP API) keyed by
  SHA-256 digest.
- Cache hot reads in **Valkey** (**BSD-3**) backed by an in-process L1 LRU cache invalidated via NATS
  `CMS_CONTROL_EVENTS` (`cms.control.cache.invalidate`, per-instance durable name,
  `allow_rollup_hdrs: false`). Default TTLs: 5 min (`bank.task`, `classroom.meta`), 1 h (`auth.jwks`);
  `maxmemory-policy: allkeys-lfu`; reconnect flushes local L1 LRU.

## Rejected Alternatives

- **Six separate PostgreSQL instances on one host**: multiplies RAM overhead, connection tuning, and
  WAL-G PITR coordination without meaningful security gain over isolated logical DBs and roles on a
  single-node deployment.
- **MinIO or Redis (RSALv2/SSPL)**: Valkey (BSD-3) keeps permissive cache licensing; Garage S3
  (AGPL-3.0, unmodified standalone server) provides a light single-node S3 footprint without embedding
  copyleft code into C++ services.
- **Custom ORM or raw string SQL everywhere**: `sqlpp23` catches column/type mismatches at compile
  time while the parameterized `libpq` escape hatch avoids fighting edge-case PostgreSQL features.

## Flip Conditions

- Independent horizontal write scaling forces splitting a logical database onto its own PostgreSQL
  primary (the zero-cross-DB-FK rule already makes that split mechanical).
- Organizational policy prohibits unmodified AGPL-3.0 standalone infrastructure containers.

## Consequences

- `gateway` and `judge` never hold database credentials.
- Schema drift, dangerous table locks, and unintended blanket DML privileges are blocked at bootstrap
  and CI time.
