# 0080 `nsjail` full-Olympiad polyglot judge with Kafel `seccomp-BPF`

Status: accepted · partially superseded by 0086

## Context

Competitive programming platforms run arbitrary untrusted student code across multiple runtimes
(native C/C++/Rust, JVM, CPython/PyPy) and multiple Olympiad task types. Relying only on container
boundaries or coarse syscalls increases escape and DoS risk, while re-deriving verdicts outside
`testlib` causes subtle divergence from contest behavior.

## Decision

Implement `judge` as a stateless worker pool holding zero PostgreSQL credentials, consuming
`cms.v1.JudgeJob` from `CMS_JUDGE_JOBS` (`discard: "new"`, `ack_wait_ns: 180s`, periodic JetStream
`InProgress` ack extension every 60s), fetching immutable SHA-256-verified bundles from Garage S3,
and publishing `cms.v1.JudgeEvent` to `cms.judge.events.<job_kind>.<job_id>`.

- Sandbox **both compilation and execution** with Google `nsjail`:
  - `clone_newnet` (no network egress during compile or run, blocking Rust `build.rs` / Python /
    Java exfiltration)
  - Read-only rootfs and explicit writable scratch bind mount sized per job
  - `RLIMIT_AS`, `RLIMIT_NPROC`, `RLIMIT_FSIZE`, and `RLIMIT_NOFILE` bounds
  - Per-language Kafel `seccomp-BPF` syscall allowlists
  - cgroups v2 accounting (`cpu.stat`, `memory.peak`, `memory.events`)
  - Explicit compile-phase limits (`compile_time_limit_ms`, `compile_memory_limit_mb`,
    `max_binary_bytes`) and execution `output_limit_bytes`
- Run custom `testlib.h` checkers and interactors in a **separate `nsjail` sandbox** isolated from
  both student processes and judge credentials.
- Enforce safe archive extraction (reject zip-slip `..` paths, symlinks, hardlinks, and
  decompression bombs exceeding declared bundle size) and truncate `message` (4 KiB) /
  `compiler_output` (64 KiB) before NATS publication.
- Support the full Olympiad task suite (`Batch`, `Interactive` two-pipe `testlib.h`,
  `IOI Grader-linked`, `Output-only`). Nothing above `testlib` re-derives a verdict.
- Manifest-driven polyglot languages: `C17` (TOI 22), `C++11`/`C++14`/`C++17` (TOI 22), `C++20`
  (`gnu++20`, IOI 2025/2026), `C++23`, `Python 3` (CPython and PyPy 3), `Java LTS` (**OpenJDK
  GPLv2+CE** inside isolated toolchain image), and `Rust`.
- In `submission`, default to IOI Best-Per-Subtask scoring with fail-fast short-circuiting and
  prerequisite subtask skipping (`SubtaskSpec.depends_on_positions`), keeping immutable
  `submission_runs` guarded by DB triggers.

```mermaid
sequenceDiagram
  autonumber
  participant NATS as NATS CMS_JUDGE_JOBS
  participant Judge as judge (zero DB)
  participant S3 as Garage S3
  participant Box as nsjail + Kafel + cgroups v2
  participant Events as NATS CMS_JUDGE_EVENTS

  NATS->>Judge: Deliver JudgeJob (ack_wait=180s)
  loop Every 60s until finished
    Judge->>NATS: InProgress heartbeat
  end
  Judge->>S3: Fetch source + task bundle (verify sha256, safe extract)
  Judge->>Box: Sandboxed compile (clone_newnet, RO rootfs, compile limits)
  Judge->>Events: Publish COMPILING / COMPILED to cms.judge.events.<kind>.<job_id>
  loop Per subtask and testcase (fail-fast optional)
    Judge->>Box: Execute student + separate nsjail testlib checker/interactor
    Box-->>Judge: verdict + cpu.stat + memory.peak + memory.events
    Judge->>Events: Publish TEST_FINISHED
  end
  Judge->>Events: Publish RUN_FINISHED
  Judge->>NATS: Ack JudgeJob
```

## Rejected Alternatives

- **Run untrusted code directly inside Docker containers without `nsjail`/`seccomp`**: lacks strict
  per-language syscall allowlists, fast cgroup v2 reset, and isolated per-test execution.
- **Give `judge` direct PostgreSQL credentials**: expands blast radius if a sandbox escape or parser
  vulnerability ever hits the judge worker.
- **Single C++-only judge**: blocks TOI/IOI polyglot practice and introductory Python/Java classes.

## Flip Conditions

- A host kernel lacks cgroups v2 delegation or unprivileged user namespaces required by `nsjail`,
  forcing a Firecracker/microVM isolation backend behind the same `CMS_JUDGE_JOBS` contract.

## Consequences

- Security policy is verifiable through a 5-language `nsjail` Kafel exploit/regression matrix.
- Periodic `InProgress` heartbeats eliminate spurious redelivery and duplicate CPU burn on long
  Olympiad runs.
