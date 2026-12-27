# 0088 Shared `nats.c` outbox mesh and durable cross-DB consumers

Status: accepted · Supersedes: ADR 0075, ADR 0077

(Partially supersedes ADR 0075 custom per-service NATS clients and ADR 0077 unrelayed outbox tables.)

## Context

Three divergent hand-rolled TCP NATS clients exist across `submission`, `judge`, and `generator`. None support TLS, and publishing sends `HPUB` without a reply subject: `submission`'s outbox relay marks `published_at = now()` as soon as local TCP `send()` succeeds, never confirming JetStream `PubAck` persistence or `discard: "new"` rejection. No Compose service bootstraps `deploy/nats/streams.json` or forwards `$JS.EVENT.ADVISORY.CONSUMER.MAX_DELIVERIES.>` advisories to `CMS_DLQ`.

Four of five outbox-writing services (`auth`, `control`, `bank`, `classroom`) run zero outbox relays. As a result, `account_closed` erasure never propagates (`submission_store.cpp` also emits `cms.domain.submission.source_delete`, missing from `streams.json` with no Garage deletion worker), `submission.graded` never updates `classroom` gradebooks or `bank` Glicko-2 ratings, `control.snapshot.updated` has no subscribers, and `L1Valkey` has zero callers. Inside `judge`, transient Garage `unavailable` failures emit terminal `system_failed` and `+ACK` instead of `-NAK`ing for retry.

## Decision

1. **Standardize on pinned Apache-2.0 `nats.c` inside `core/`**:
   - Delete all three hand-rolled NATS TCP clients and expose one TLS-capable, thread-safe `core/` wrapper supporting JetStream `PubAck` verification (`Msg-Id` dedup), pull consumers, heartbeats (`InProgress`), and clean reconnects.
2. **Shared `core::OutboxRelay` and `core::DomainEventConsumer` wired into all DB services**:
   - Every outbox-writing service (`auth`, `control`, `bank`, `classroom`, `submission`) runs `OutboxRelay`, marking `published_at = now()` strictly after receiving JetStream `PubAck`.
   - Durable consumers (`domain-event-{submission,classroom,bank,control,generator}` and `service-config-watcher-<service>-<instance>`) drive:
     - `cms.domain.auth.account_closed` -> `submission`, `classroom`, `bank`, `generator` erasure.
     - `cms.domain.submission.source_delete` (added to `CMS_DOMAIN_EVENTS`) -> `submission` Garage S3 deletion worker.
     - `cms.domain.submission.graded` -> `classroom` gradebook update and `bank` Glicko-2 mastery update.
     - `cms.control.snapshot.updated` / `cms.control.cache.invalidate` -> live config reload and `L1Valkey` invalidation.
3. **Stream bootstrap, DLQ bridge, and retryable judge failures**:
   - Add an idempotent `nats-bootstrap` one-shot Compose service creating streams from `deploy/nats/streams.json` and binding the DLQ advisory bridge.
   - Split `judge` errors into retryable (`ErrorCode::unavailable` -> delayed `-NAK` up to `max_deliver`) vs terminal (`invalid_argument`/`conflict` -> `fail_system` + `+ACK`).

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Producer Service
    participant Relay as core::OutboxRelay (auth/control/bank/classroom/submission)
  end
  box Message Bus (TLS + ACL)
    participant NATS as NATS JetStream (nats-bootstrap + DLQ)
  end
  box Consumers
    participant Judge as judge-broker
    participant Dom as Domain Consumers (classroom / bank / submission / generator)
  end

  Relay->>NATS: nats.c JetStream Publish (Nats-Msg-Id, TLS)
  NATS-->>Relay: PubAck persisted (or error -> keep unpublished, backoff retry)
  Relay->>Relay: Mark outbox_events.published_at = now()
  NATS->>Dom: Durable pull delivers submission.graded / account_closed / source_delete
  NATS->>Judge: Durable pull delivers CMS_JUDGE_JOBS
  Judge->>NATS: Transient S3 blip -> delayed -NAK (retried cleanly)
```

## Rejected Options

- **Option B — Unify the 3 custom C++ NATS clients into a custom OpenSSL-TLS + `PubAck` engine**: avoids adding `nats.c`, rejected due to ongoing maintenance and concurrency bug risk (already seen in `generator/src/nats_transport.cpp`).
- **Option C — `nats.c` for judge queue only + synchronous gRPC fan-out for domain events**: simpler happy-path tracing, rejected because it couples service uptime across `auth`, `submission`, `classroom`, and `bank` and still requires durable retry for erasure compliance.

## Flip Conditions

- Flips to a custom unified C++ NATS client only under a hard zero-new-C-dependency policy.
- Flips to synchronous gRPC domain fan-out only if callers require inline request-level confirmation of every downstream update and accept tighter uptime coupling.
