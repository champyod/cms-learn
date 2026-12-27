# 0089 Multiplexed NATS SSE and bounded gateway backpressure

Status: accepted · Supersedes: ADR 0076

(Partially supersedes ADR 0076 SSE transport implementation; ADR 0094 separately amends ADR 0076 editor highlighting.)

## Context

`services/gateway/src/server_main.cpp` validates `CMS_GATEWAY_NATS_URL` optionally and discards it. Live SSE currently spawns one OS `std::thread` and one blocking 1-hour gRPC server-stream (`StreamJudgeEvents`) per watched submission, colliding with `submission`'s `pids: 256` limit. `JudgeStreamHub` rejects a second `session_key` watching the same topic (blocking teachers from watching alongside students), and `submission`'s in-memory `JudgeEventStreamHub` wipes on restart and skips replay when `after_event_seq == 0`.

On the HTTP hot path, `CMS_GATEWAY_WORKERS: "8"` feeds an unbounded `std::deque` with zero `503` load shedding, `POST /submissions` calls `bank` twice synchronously, `judge` pulls `batch: 1` sequentially, and PostgreSQL's `1536m` container limit risks OOM under `shared_buffers = 512MB` plus `102` active connections at `work_mem = 8MB`.

## Decision

1. **Multiplexed read-only `nats.c` SSE consumer in `gateway` (restoring `backend-spec.md` §6.1)**:
   - On SSE open, `gateway` executes one short unary `GetSubmission` RPC (authz + persisted PostgreSQL snapshot + `stream_topic` + `last_seq`), pushes that snapshot immediately, then tails live updates from one shared `nats.c` consumer on `cms.judge.events.submission.>` (`judge-events-gateway-<instance>` with a strictly read-only NATS ACL).
   - Maintain independent per-viewer cursors so students, teachers, and multiple tabs can watch the same submission simultaneously, and restarts recover cleanly from Postgres snapshot + JetStream tail.
   - Retire blocking thread-per-stream `StreamJudgeEvents` proxying.
2. **Bounded shedding pools and async gRPC**:
   - Separate read and write pools in `gateway` with bounded queues returning `503 Retry-After` under overload, transitioning gRPC client calls to async callbacks resuming Drogon coroutines without pinning OS threads.
3. **Eliminate duplicate RPCs and right-size runtime capacity**:
   - Cache immutable `(task_id, task_version)` grading metadata in `L1Valkey` (invalidated by ADR 0088 events) to remove the redundant `bank` RPC on submit.
   - Support multi-slot `judge` worker concurrency.
   - Raise PostgreSQL container memory limit to `>= 2048m` aligned with `shared_buffers` and `work_mem`.

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Browsers (Student + Teacher)
    participant UI as SSE Clients
  end
  box Gateway (Drogon BFF)
    participant GW as cms-gateway (bounded pools + RO nats.c)
  end
  box Core Data and Bus
    participant Sub as cms-submission
    participant NATS as NATS JetStream
  end

  UI->>GW: Open SSE GET /submissions/:id/events (student + teacher)
  GW->>Sub: Unary GetSubmission (authz + DB snapshot + last_seq)
  Sub-->>GW: Snapshot returned immediately (0 held threads)
  GW-->>UI: Send initial snapshot frame (instant restart recovery)
  NATS->>GW: 1 shared RO consumer (cms.judge.events.submission.>)
  GW-->>UI: Fan out to independent per-viewer cursors (both student & teacher)
```

## Rejected Options

- **Option B — Async gRPC Callback/Reactor `StreamJudgeEvents` on `submission` + Postgres catch-up**: keeps `gateway` off NATS, rejected because `submission` absorbs all viewer fan-out load and requires complex C++ async Reactor lifetime management.
- **Option C — Capped SSE pool (~64) with HTMX short-polling fallback**: smallest diff, rejected because it violates the live-push rule (no timer polling), degrades UX above 64 viewers, and increases contest DB read QPS.

## Flip Conditions

- Flips to async gRPC Callback streaming if `gateway` must strictly speak gRPC only (never even a read-only NATS subscription).
- Flips to capped SSE + polling only if the no-polling rule is waived for peak contest traffic.
