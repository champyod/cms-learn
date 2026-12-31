# 0083 Generator isolation behind NATS JetStream and fork/exec workers

Status: accepted · partially superseded by 0086, 0091

## Context

The existing 7-step task generator (`generator/`) executes LLM calls, proof checks, and subprocess
compiles that can crash, leak memory, or stall for minutes. Previously it shared the main database
with direct foreign keys to `tasks`, coupling generation failures to core serving tables.

## Decision

Preserve the existing 7-step `generator/` pipeline with **zero new generation stages** while
isolating its database and process lifecycle:

- Isolate persistence in `cms_generator` (`services/generator/migrations/0001_init.sql`) with
  `generation_jobs` (adding `cancelled` to `generation_state` plus max lengths on `brief` [2000] and
  `description` [16000]), `generation_candidates`, `generation_artefacts`,
  `generation_specifications`, `generation_solutions`, `generation_programs`, `generation_cases`,
  and `generation_approvals` (explicitly carrying the existing ADR `0073` human approval boundary
  inside `cms_generator` rather than adding a new feature).
- Restore all four intra-DB triggers from `deploy/schema/generation.sql`:
  `generation_jobs_move_forward`, `generation_jobs_start_queued`,
  `generation_candidates_one_decision`, and `generation_artefacts_are_cited`. Only
  `generation_jobs_done_needs_certificate` moves across the service boundary to
  `BankService::RecordCertification` (`cms_bank.certification_records`). Legacy
  `generator/src/certify.cpp` migrates off direct `tasks`/`generation_certificates` writes in Wave 4.
- Keep `bigint GENERATED ALWAYS AS IDENTITY` primary keys for compatibility with existing
  `generator/` code and store logical `task_id` + `task_version` with **zero foreign key** to
  `cms_bank.task_revisions`.
- Separate workqueue and cancellation channels:
  - `CMS_GENERATOR_JOBS` (`workqueue`, `discard: "new"`, `ack_wait_ns: 600s`, `InProgress` heartbeat
    every 120s) carries only `cms.generator.jobs.run` (`cms.v1.GeneratorJobCommand` with
    `idempotency_key` and `deadline_at`).
  - `CMS_GENERATOR_CANCEL` (`limits`, broadcast durable `generator-cancel-<replica>`) carries
    `cms.generator.cancel.<job_id>` (`cms.v1.GeneratorCancelCommand`) so full worker slots never
    head-of-line block cancellations and every replica receives cancel signals immediately.
- For each job, spawn a fresh `fork()`/`exec()` child process with `setpgid(0, 0)` and
  `prctl(PR_SET_PDEATHSIG, SIGTERM)`, reaping zombies via `waitpid()`. On cancellation or wall-clock
  `deadline_at`, signal the entire process group with `SIGTERM`, escalating to `SIGKILL` after a
  10-second grace window. Enforce per-org LLM budget and concurrency caps.
- Call `control` and `bank` exclusively over gRPC (mTLS + `PASETO v4.public`), and submit judge
  probes/certifications exclusively over NATS `CMS_JUDGE_JOBS`.

```mermaid
sequenceDiagram
  autonumber
  participant Jobs as NATS CMS_GENERATOR_JOBS
  participant Cancel as NATS CMS_GENERATOR_CANCEL
  participant Daemon as generator daemon
  participant Child as fork/exec child (setpgid)
  participant DB as cms_generator
  participant Bank as bank (gRPC)

  Jobs->>Daemon: GeneratorJobCommand (run, deadline_at)
  Daemon->>Child: fork/exec (setpgid + PR_SET_PDEATHSIG)
  Child->>DB: Record 7-step artefacts (bigint job_id)
  Child->>Bank: RecordCertification / UpsertDraftRevision
  alt Cancel broadcast received
    Cancel->>Daemon: GeneratorCancelCommand (broadcast)
    Daemon->>Child: SIGTERM process group -> 10s grace -> SIGKILL
    Daemon->>DB: Transition state to cancelled
  end
  Daemon->>Daemon: Reap child via waitpid()
  Daemon->>Jobs: Ack run command
```

## Rejected Alternatives

- **Run 7-step jobs as threads inside a long-lived daemon**: risks heap corruption, leaked descriptors,
  or unkillable blocking calls taking down the queue consumer.
- **Keep cancel commands inside `CMS_GENERATOR_JOBS` workqueue**: full worker slots block cancels and
  multi-replica consumers route cancels to the wrong host.
- **Keep foreign keys into `bank.tasks`**: violates per-service database isolation and blocks
  independent migrations.

## Flip Conditions

- Job volume exceeds single-host CPU/RAM capacity, motivating horizontal daemon replicas sharing the
  `generator-daemon` durable pull consumer while each subscribes independently to
  `CMS_GENERATOR_CANCEL`.

## Consequences

- Crashes, OOMs, or hung prover subprocesses are cleanly contained and reaped inside one process
  group without stranding LLM spend.
- Certification evidence lands in `cms_bank.certification_records` through `BankService`, keeping
  publication gating centralized in `bank`.
