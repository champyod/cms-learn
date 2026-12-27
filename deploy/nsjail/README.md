# nsjail sandbox profiles for the Wave 4 judge

`services/judge` is a stateless worker: it holds zero PostgreSQL credentials, consumes
`cms.v1.JudgeJob` from `CMS_JUDGE_JOBS`, and runs every compile, execution, checker, and interactor
inside its own `nsjail` sandbox. This directory is the declarative half of that contract.

| File | Purpose |
|---|---|
| `languages.json` | Manifest of the ten polyglot profiles (`C17`, `C++11/14/17/20/23`, `Python 3` CPython and PyPy 3, `Java LTS`, `Rust`), compile/run argv templates, per-phase Kafel policy file names, and the separate checker/interactor program profiles. |
| `kafel/*.kafel` | Per-language, per-phase Kafel seccomp-BPF allowlists. Every policy is default-deny (`USE <policy>` plus a `DEFAULT KILL` or `DEFAULT KILL_PROCESS` action) and its ALLOW block omits network egress, mount, namespace, ptrace, and credential syscalls. The Java policies return `EPERM` for `socket`, `connect` and `setsockopt` from an explicit `ERRNO(1)` deny block; `socketpair` and `recvfrom` appear only for AF_UNIX runtime IPC (Java run, rust compile). |
| `README.md` | This contract and the host prerequisites the live sandbox proof needs. |

## Profile contract

Every generated `nsjail` configuration sets:

- `clone_newnet: true` on compile, run, checker, and interactor (no network egress during any phase).
- A read-only rootfs bind (`/` -> `/`) and an explicit writable scratch mount (`/work`), bounded by the
  sandbox `rlimit_fsize`; a per-job disk quota is not enforced by the bind mount.
- `rlimit_as`, `rlimit_nproc`, `rlimit_fsize`, `rlimit_nofile`, and a wall-clock `time_limit`.
- `seccomp_string` containing the language-and-phase Kafel allowlist loaded from `kafel/`.
- The worker owns the cgroup v2 child (`<job_id>-<role>`): it writes `memory.max`, `memory.swap.max`,
  `pids.max`, and `cpu.max`, attaches the nsjail child PID to `cgroup.procs`, and reads `cpu.stat`,
  `memory.peak`, and `memory.events` after each phase. The rendered nsjail config keeps
  `use_cgroupv2: false` so nsjail neither creates a sibling `NSJAIL.<pid>` cgroup nor overrides the
  worker limits and accounting.
- Compile-phase walls from `compile_time_limit_ms` and `compile_memory_limit_mb`, plus
  `max_binary_bytes`; execution walls from `time_limit_ms`, `memory_*_limit_mb`, and
  `output_limit_bytes`.

The Java run profile adds `-XX:-UseContainerSupport` so the JVM does not print its cgroup container
warning on stdout.

Checkers and interactors never share a sandbox with the student process: each gets its own
configuration with only the task's checker/interactor binary and the input/output/answer files
mounted. An interactive task wires the interactor's stdout to the contestant's stdin and the
contestant's stdout to the interactor's stdin (two pipes), passes `input answer` as arguments, and
maps exit code `0` to "run the checker next", `1` to `wrong_answer`, and anything else to
`system_failed`.

## Judge worker executable

`cms_judge_worker` (built from `services/judge`, links zero PostgreSQL/libpq) is the file-driven
lifecycle adapter over the injected `MessageStream`, `BundleReader`, `EventPublisher`, and
`SandboxExecutor` seams. It:

1. Pulls a job message, parses the `cms.judge.jobs.<kind>` subject and decodes `cms.v1.JudgeJob`.
2. Reads the source ObjectRef and optional task archive ObjectRef through a bundle reader,
   verifying size and SHA-256 before use.
3. Extracts the task archive into a fresh directory with the safe archive rules below.
4. Writes the rendered nsjail textproto config, creates a fresh cgroup v2 child (removing a stale
   child of the same name first), attaches the nsjail child PID to that cgroup, binds the task
   `input.txt` to stdin for the student run phase, executes the configured **absolute** nsjail path
   (`--nsjail` flag, never PATH lookup), and ticks the JetStream `InProgress` heartbeat every
   `ack_wait / 3` while waiting for the phase.
5. Reads `cpu.stat`, `memory.peak`, and `memory.events` before removing the cgroup child, applies
   the compile/output/binary limits, and publishes `COMPILING`, `COMPILED`, `TEST_FINISHED`,
   `SUBTASK_FINISHED`, and `RUN_FINISHED` (or `SYSTEM_FAILED`) with the 4 KiB message and 64 KiB
   compiler-output caps.
6. Acknowledges the job only after the terminal event is published; a payload that cannot be
   decoded is left unacknowledged.

Task archive layout consumed by this adapter: `input.txt` and `answer.txt` (required), `checker`,
optional `interactor` and `grader.cpp`, and optional `score.txt` (subtask maximum, default 100).
The student source bundle is written to `/work/<source_filename>`; the captured output is
`/work/output.txt` and is mounted read-only as `/data/output` only in the checker sandbox.
The student run sandbox mounts `/data/input` and never `/data/answer`; checker/interactor
sandboxes use their own scratch directories and read-only mounts of `input`, `answer`, and (for the
checker) `output`. Interactive two-pipe execution is planned and tested as a contract
(`olympiad.cpp`), but this single-process worker adapter does not yet run the two processes
concurrently and fails closed with `system_failed` for `interactive` jobs until the pipe bridge is
implemented.

## Pinned tooling

| Component | Pinned target | Licence | Notes |
|---|---|---|---|
| `nsjail` | v3.4 | Apache-2.0 | Deployment path `/usr/sbin/nsjail`; worker requires an absolute path and checks executability at startup. |
| Kafel policy language | bundled with nsjail v3.4 | Apache-2.0 | Policies live in `kafel/`; each is default-deny `POLICY ... { ALLOW { ... } } USE ... DEFAULT <deny action>`. Syscall numbers the bundled Kafel table predates (`fstat`, `statx`, `rseq`, `clone3`, `faccessat2` on x86_64) are declared with `#define` above the policy. The Java policies return `EPERM` for `socket`, `connect` and `setsockopt` so the JVM's optional probes do not kill it, and default to `KILL_PROCESS` because plain `KILL` ends only the calling thread. `socketpair` and `recvfrom` are allowed only where a runtime's AF_UNIX IPC needs them; `socket` and `connect` stay denied. The checker allows `readlinkat`; the Rust run policy allows `statx` and the `dup`/`fcntl` pair the runtime's stdio uses; the native and JVM policies allow `fstat` for static glibc stdio. |
| cgroups v2 | Linux kernel interface | n/a | `cpu.stat`, `memory.peak`, `memory.events`; delegated root configured at runtime. |

These versions and licences are the figures to enter in `docs/dependencies.md` (see docs/dependencies.md).

## Host prerequisites for the live proof

The C++ library and its tests exercise the pure profile logic: manifest parsing, Kafel text
validation, nsjail textproto rendering, archive validation, cgroup accounting parsers, olympiad
plans, heartbeat intervals, and protobuf event codecs. Executing the generated configurations
requires a host that provides all of the following, none of which is present in the build runner:

1. An `nsjail` binary on the judge image (`nsjail --version`).
2. A writable cgroup v2 hierarchy delegated to the judge service user (`cgroup.controllers`,
   `cgroup.subtree_control` with `cpu memory pids`, and `/sys/fs/cgroup` mounted as cgroup2).
3. Unprivileged user-namespace creation enabled (`kernel.unprivileged_userns_clone=1` or an
   equivalent capability set) so `nsjail` can build the mount, PID, and network namespaces.
4. The polyglot toolchains named in `languages.json` (`gcc`, `g++`, `python3`, `pypy3`, `javac`,
   `java`, `rustc`), plus the task's `testlib.h` checker and interactor binaries.
5. The `cms.v1` judge event/job NATS subjects (`CMS_JUDGE_JOBS`, `CMS_JUDGE_EVENTS`) and a
   SHA-256-verified object-store reader for source and task bundles.

In the split topology `judge-broker` (uid 10001) and `judge-runner` (uid 0) share the handoff
volume: handoff directories are 0777 and handoff files 0664 so either user can claim, read, and
clean job, bundle, result, and event files across the boundary.

The rendered configurations drop the environment (`keep_env: false`) and set only `PATH`,
`TMPDIR=<workdir>` and `HOME=<workdir>`, so `gcc`/`collect2` find `ld`, `rustc` finds `cc` and a writable
temporary directory, and Python's `site` does not look the user up through nscd. `rlimit_as` and
`rlimit_fsize` are rendered in MiB (nsjail's unit) and `rlimit_nproc_type: VALUE` makes the process cap
effective.

Until these exist on the runner, live sandbox execution is host-blocked; the generated
configurations are covered by unit tests and are not claimed as live-proven.
