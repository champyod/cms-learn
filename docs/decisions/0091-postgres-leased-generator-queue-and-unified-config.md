# 0091 Postgres-leased generator queue, `GeneratorService` gRPC, and unified `CMS_*` config

Status: accepted · Supersedes: ADR 0083

(Partially supersedes ADR 0083 NATS `CMS_GENERATOR_JOBS` and `CMS_GENERATOR_CANCEL` queueing; ADR 0086 separately removes local untrusted code execution from `generator`. All 7 existing generation steps remain preserved verbatim.)

## Context

`proto/cms/v1/generator.proto` defines `GeneratorService` (`EnqueueGenerationJob`, `GetGenerationJob`, `CancelGenerationJob`, `RecordApproval`), yet no binary serves `:8443`. Meanwhile, `generator/src/daemon.cpp` coordinates a dual NATS + Postgres state machine where:
- Quota rejections immediately `-NAK` jobs without delay, exhausting `max_deliver: 2` in `<50ms` and dropping queued jobs silently.
- Graceful `SIGTERM` calls `fail_job()` (terminal), wasting LLM spend on container restarts.
- `CMS_GENERATOR_CANCEL` uses `deliver_policy: "new"`, dropping cancels issued during restarts.

Yet `generator/src/claim.cpp` already implements an atomic Postgres `FOR UPDATE SKIP LOCKED` lease queue with per-org quota control. Separately, `generator/src/config.cpp` uses a conflicting `CMSLEARN_*` env dialect and plaintext `CMSLEARN_SEAL_KEY` (32 raw bytes), and first-time deployment requires manually creating 33+ secret files plus manual Garage/NATS setup.

## Decision

1. **Serve `GeneratorService` gRPC on `:8443`** inside `cms_generate_daemon` (or its control thread) over `step-ca` mTLS + session-bound `PASETO v4.public`.
2. **Single-source Postgres `SKIP LOCKED` queue + `LISTEN/NOTIFY`**:
   - Retire `CMS_GENERATOR_JOBS` and `CMS_GENERATOR_CANCEL` NATS streams (removed from `deploy/nats/streams.json` once the generator runtime cutover completes; 5 active streams remain).
   - Enqueue inserts `queued` into `cms_generator.generation_jobs` and emits `NOTIFY generator_wake`.
   - Workers claim rows with `FOR UPDATE SKIP LOCKED` enforcing global and per-org concurrency quotas fairly in SQL — zero FIFO head-of-line `-NAK` churn.
   - `CancelGenerationJob` persists `cancelled` synchronously in Postgres; running workers check cancellation on wake/heartbeat.
   - On `SIGTERM`, release active leases cleanly back to `queued` (never terminal `failed`) so jobs resume safely after restart.
   - Keep `account_closed` erasure wired via `CMS_DOMAIN_EVENTS` (`domain-event-generator`) and route untrusted verification probes through `CMS_JUDGE_JOBS` (ADR 0086).
3. **Unified `CMS_*` config + `stack-init` + `make dev-up`**:
   - Migrate `generator/src/config.cpp` onto `cms::rpc::RuntimeConfig` (`DATABASE_URL`, `CMS_NATS_URL`, `CMS_S3_*`, `AWS_ACCESS_KEY_ID`/`AWS_SECRET_ACCESS_KEY`, `CMS_BANK_ENDPOINT`, `CMS_CONTROL_ENDPOINT`) and replace plaintext `CMSLEARN_SEAL_KEY` with `/run/secrets/generator_seal_key` parsed by the shared key loader.
   - Promote `tools/bench/stack/provision.ts` logic into an idempotent `stack-init` one-shot container creating Garage layout/buckets (`cms-learn`, `submissions`) and NATS streams declaratively.
   - Provide `deploy/docker-compose.dev.yml` + `make dev-up` generating ephemeral local secrets for one-command live local development.

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Gateway / Teacher
    participant GW as cms-gateway
  end
  box Generator (internal-only, :8443 gRPC)
    participant Gen as cms-generator (cap=2, 1/org)
  end
  box State Store
    participant PG as cms_generator (SKIP LOCKED)
  end

  GW->>Gen: EnqueueGenerationJob #1, #2, #3 (mTLS gRPC :8443)
  Gen->>PG: INSERT queued + NOTIFY generator_wake
  Gen->>PG: Claim via FOR UPDATE SKIP LOCKED (global=2, fair per-org=1)
  Note over Gen,PG: Job #3 remains safely queued with zero NAK churn
  GW->>Gen: CancelGenerationJob #2 during restart
  Gen->>PG: UPDATE state='cancelled' synchronously
  Note over Gen: SIGTERM releases Job #1 lease back to queued (resumes cleanly); #2 stops on cancel
```

## Rejected Options

- **Option B — Hardened `nats.c` gate-before-pull on `CMS_GENERATOR_JOBS`/`CMS_GENERATOR_CANCEL`**: preserves all 7 streams verbatim, rejected because it maintains a redundant dual Postgres+NATS state machine and suffers per-org FIFO delayed-`-NAK` churn for a 2-slot workload.
- **Option C — Split `generator-api` and `generator-worker` containers**: adds a 9th service image and cert while keeping Option B's dual-state complexity.

## Flip Conditions

- Flips to hardened `nats.c` gate-before-pull if strict verbatim preservation of the 7-stream diagram outweighs single-source-of-truth simplicity.
- Flips to split `generator-api` + `generator-worker` if generator workers must scale onto remote hosts with zero `cms_generator` Postgres credentials.
