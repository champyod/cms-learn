# 0075 Eight-service C++26, gRPC, and NATS JetStream topology

Status: accepted · partially superseded by 0088

## Context

The legacy layout mixed a monolithic API process, a Rust `Cargo.toml` / `cmsctl` toolchain, and direct
shared-database access between web handlers, control-plane writers, judge workers, and the generator.
That blurred blast radii: a bug in the HTTP layer or judge could reach unrelated tables, and keeping
two compiled toolchains (C++ and Rust) doubled CI, audit, and dependency maintenance overhead.

## Decision

Standardize the entire backend on pure CMake + C++26 across eight services (`gateway`, `auth`,
`control`, `bank`, `classroom`, `submission`, `judge`, `generator`), `testlib` checkers, and a C++26
`cmsctl` CLI, retiring the Rust `Cargo.toml` / Rust `cmsctl` tooling.

- Pin a single verified C++26 compiler/ABI matrix (Clang or GCC version pinned in
  `cmake/ProjectSettings.cmake`) confirming compatibility with `sqlpp23`, `Drogon`, `grpc++`, and
  `opentelemetry-cpp`.
- Synchronous East-West RPCs use gRPC + Protobuf (`proto/cms/v1/*.proto`) over HTTP/2 secured by
  `step-ca` 24h mTLS (`grpc++` `FileWatcherCertificateProvider`, zero `docker.sock` mount) and
  short-lived `PASETO v4.public` caller assertions.
- Asynchronous queues, per-test judge streams, config broadcasts, cancellations, DLQ advisories, and
  cross-service domain events use NATS JetStream (`deploy/nats/streams.json`) with **raw serialized
  `cms.v1.<Message>` protobuf bytes** plus mandatory headers (`Nats-Msg-Id`, `traceparent`,
  `x-request-id`, `x-cms-proto-type`), fed by each service's transactional `outbox_events` table.
- `gateway` and `judge` hold zero PostgreSQL credentials.

```mermaid
sequenceDiagram
  autonumber
  participant Caller as Caller Service
  participant DB as Caller PostgreSQL DB
  participant Relay as Outbox Relay
  participant NATS as NATS JetStream
  participant Peer as Peer Service

  Caller->>Peer: Sync gRPC (mTLS + PASETO v4.public)
  Peer-->>Caller: Typed Protobuf response
  Caller->>DB: TX write domain row + outbox_events
  Relay->>DB: Poll next_attempt_at WHERE published_at IS NULL
  Relay->>NATS: Publish raw protobuf + Nats-Msg-Id + traceparent
  NATS-->>Peer: Durable push/pull delivery (per-service durable)
  Relay->>DB: Mark published_at
```

## Rejected Alternatives

- **Keep Rust `cmsctl` beside C++26 services**: forces duplicate Protobuf/mTLS/crypto builds and
  divergent security checks for no user-visible benefit.
- **Direct shared PostgreSQL access across services**: breaks independent migration ownership and
  allows `gateway` or `judge` compromises to touch auth or control tables.
- **Pure HTTP/JSON REST internally**: lacks strict schema compilation, streaming ergonomics, and
  shared wire contracts with NATS payloads.

## Flip Conditions

- A hard dependency required only by a single service has no maintained C++26 or C ABI library.
- East-West fan-out exceeds single-node NATS JetStream throughput and requires a clustered quorum
  topology.

## Consequences

- One compiler toolchain, one sanitizer/tidy gate, and one Protobuf contract directory govern all
  eight services and `cmsctl`.
- Every cross-service read/write pays explicit gRPC or outbox/NATS latency instead of SQL joins,
  making service boundaries enforceable and auditable.
