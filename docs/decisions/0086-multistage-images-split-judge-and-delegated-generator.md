# 0086 Multi-stage images, split networkless judge, and delegated generator execution

Status: accepted · Supersedes: ADR 0080, ADR 0083

(Partially supersedes ADR 0080 judge container topology and ADR 0083 local generator code execution; ADR 0091 separately amends ADR 0083 queueing.)

## Context

The single-stage `gcc:16.2.0-trixie` image in `deploy/services/Dockerfile` runs `COPY . .` before installing toolchains and ships `g++`, `rustc`, `javac`, `pypy3`, `curl`, `/usr/sbin/nsjail`, and `/src` inside all eight containers — including internet-facing `gateway` and secret-holding `auth` and `control`.

Meanwhile, `judge` runs as `user: "0:0"` with `cgroup: host`, `seccomp:unconfined`, `NET_ADMIN`, writable `/sys/fs/cgroup`, and the exact same read/write Garage S3 credentials used by PostgreSQL WAL-G backups (`s3://<bucket>/wal-g`). Inside `judge`, `CgroupV2::create` allocates a directory that `nsjail` never joins, so `cpu.stat` and `memory.peak` accounting reads an empty cgroup.

In parallel, `generator` sits on both `internal` and `egress`, holds `cms_generator` DB credentials, shared Garage RW keys, plaintext `CMSLEARN_SEAL_KEY`, and `content:publish` scope, yet compiles and runs untrusted LLM-written C++ locally under a `DEFAULT ALLOW` denylist sandbox.

## Decision

1. **Three-tier multi-stage image topology**:
   - `deps-base` (cached independently of repo source): pinned OS packages and source builds (`trantor`, `drogon`, `tree-sitter`, `tree-sitter-c`, `nats.c`), plus child stages `deps-generator` (`simdjson`, `sqlpp23`, `aws-sdk-cpp`) and `deps-nsjail` (`nsjail`, `kafel`).
   - `builder`: copies only build inputs (`cmake/`, `proto/`, `core/`, `db/`, `services/`, `generator/`, `cmsctl/`), links `-static-libstdc++ -static-libgcc`.
   - `runtime-slim` (`debian:trixie-slim`, target `<150 MB`): used by `gateway`, `auth`, `control`, `bank`, `classroom`, and `submission` — zero compilers, zero JDK/rustc/nsjail, zero `/src`.
   - `runtime-judge`: `runtime-slim` plus `/usr/sbin/nsjail` and the polyglot runtimes (`gcc`/`g++`, `python3`, `pypy3`, `openjdk-21-jdk-headless`, `rustc`).
   - `runtime-generator`: `runtime-slim` plus `/usr/local/share/cms-learn/content` — zero local compilers or `nsjail`.
2. **Split judge privilege boundary**:
   - `judge-broker` (`USER 10001:10001`, `cap_drop: [ALL]`): holds NATS credentials and a read-only Garage key scoped strictly to task and submission bundles (never WAL-G). Writes verified bundles to an ephemeral scratch volume shared with `judge-runner`.
   - `judge-runner` (`network_mode: none`): zero NATS, zero S3, zero DB credentials. Runs `nsjail` with a tailored seccomp profile (no `unconfined`), no `NET_ADMIN`, and a delegated cgroup v2 subtree (`/sys/fs/cgroup/cms-judge`).
   - Wire `CgroupV2` and `nsjail_sandbox` onto the exact same cgroup directory so CPU, memory peak, and OOM accounting reflect the sandboxed process.
3. **Zero untrusted code execution in `generator` + isolated LLM egress**:
   - Delegate all untrusted LLM-generated oracle, validator, checker, and prover compilation/execution to `judge` over `CMS_JUDGE_JOBS`.
   - Move outbound LLM HTTPS calls behind a minimal `llm-egress-proxy` container (attached to `egress` and a private generator link, enforcing post-DNS public-IP-only filtering, zero DB/S3/mTLS access) so `generator` is `internal`-only.
   - Strip `content:publish` from `cms-generator` in `services/auth/src/mint_scope.cpp` to enforce the ADR 0073 human approval gate.
   - Isolate WAL-G backup buckets/keys from all application, judge, and generator services, and move `CMSLEARN_SEAL_KEY` into a mounted secret file (`/run/secrets/generator_seal_key`).

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Untrusted Input
    participant Code as Student / LLM Code
  end
  box Compute Zone
    participant Broker as judge-broker (10001, RO S3)
    participant Runner as judge-runner (network_mode:none)
  end
  box Credentialed Internal Zone
    participant Gen as generator (internal-only)
    participant Store as NATS / Garage (WAL-G isolated)
    participant Proxy as llm-egress-proxy (egress)
  end

  Gen->>Proxy: HTTPS LLM API call (public-IP-only DNS filter)
  Gen->>Store: Publish verification probe to CMS_JUDGE_JOBS (no local c++)
  Store->>Broker: Deliver job via NATS TLS (scoped judge ACL)
  Broker->>Store: Fetch bundle with RO task/source key (WAL-G denied)
  Broker->>Runner: Stage verified bundle on shared scratch volume
  Code->>Runner: Compile and execute in nsjail + Kafel + delegated CgroupV2
  Runner--xStore: Blocked (no network namespace, zero creds)
  Runner-->>Broker: Verdict + accurate CgroupV2 cpu/memory/OOM stats
  Broker->>Store: Publish verdict to CMS_JUDGE_EVENTS
```

## Rejected Options

- **Option B — Firecracker / Kata MicroVMs with presigned S3 URLs**: stronger guest-kernel boundary, rejected for single-server launch because it requires `/dev/kvm` bare-metal or nested-virt hosts, guest-kernel CVE patching, and higher RAM/cold-start overhead.
- **Option C — Single rootless `judge` container with direct generator egress**: fewer containers, rejected because `nsjail` would share a network namespace with NATS/S3 credentials and `generator` would stay dual-homed on `internal` and `egress`.

## Flip Conditions

- Flips to MicroVM / Kata if public untrusted contests run on `/dev/kvm` bare-metal hardware and require hardware-virtualized isolation against host Linux kernel zero-days.
- Flips to single rootless `judge` only if container count strictly outweighs isolating NATS/S3 credentials from the `nsjail` execution namespace.
