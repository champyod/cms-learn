# Wave 6 verification harnesses

The proof bar of `docs/architecture/backend-spec.md` section 8 and ADR 0085 lives here. Every harness is
two halves: a static contract gate that runs anywhere `bun` and `bash` exist, and a live half that runs
when the host carries the tools and images it needs.

## Exit codes — BLOCKED is not a pass

Every live wrapper uses the same three outcomes:

| Exit | Meaning |
|---|---|
| `0` | every piece ran and passed |
| `1` | an assertion failed (or `--require-all` saw a BLOCKED piece) |
| `77` | BLOCKED: the runnable pieces passed, at least one live piece did not run because a prerequisite is absent; the wrapper prints `BLOCKED  <piece> - <prerequisite>` and `NOT pass` |
| `2` | usage or a refused benchmark input / version, naming every missing item |

CI never translates `77` into a green step: the live steps fail on `77` and print what the runner lacks.
Use `--require-all` to turn any blocked piece into exit 1.

| Harness | Static gate | Live half |
|---|---|---|
| `security-matrix/` | `run.sh --static-only` runs `check.ts`: 5 languages (C17, C++20, Python 3, Java LTS, Rust) x 5 attacks (fork bomb, network exfil, MLE, TLE, SIGSYS), default-deny Kafel policies that never allow network egress, escape, ptrace or symlink syscalls and name only syscalls in the bundled Kafel table (or a `#define`), and rendered nsjail configs that keep `clone_newnet`, a read-only rootfs, one writable `/work`, MiB-unit rlimits with `rlimit_nproc_type: VALUE`, a toolchain `PATH`/`TMPDIR`/`HOME` and cgroup v2 caps. | `run.sh` runs `live.ts`: compiles and runs one probe per cell through `nsjail --config` (`NSJAIL_BIN` respected) with the judge's textproto shape and the manifest's Kafel policy, then requires positive evidence per attack (fork count bounded or SIGSYS kill; `network=blocked` or SIGSYS; `mle=failed` or killed; killed inside the wall window; SIGSYS for the symlink probe). Cell trees live under `$XDG_CACHE_HOME/cms-learn/security-matrix/cell-<pid>-*`; the next run sweeps cells left by a killed process. Blocked (exit 77) without nsjail v3.4, a writable cgroup v2 hierarchy with cpu/memory/pids, unprivileged user namespaces that pass `unshare -Urn`, and the five toolchains. A scratch container needs `--privileged --cgroupns=host` (a read-only `/sys/fs/cgroup` or Docker's default seccomp blocks the run), and its `XDG_CACHE_HOME` must be on a path the jail's mapped uid can traverse. |
| `e2e/` | `run.sh --static-only` runs `contract.ts`: 6 logical databases and their least-privilege roles/timeouts, 7 NATS JetStream streams and required headers, step-ca 24h mTLS with zero `docker.sock`, Valkey `allkeys-lfu`, Garage S3, and `manifest.json` numbers matching the backend spec. | `run.sh` runs five real drivers. **PostgreSQL** (`pg-live.sh`): scratch server from `initdb`/`psql` or an ephemeral `--network none` container from a digest-pinned image (from `deploy/postgres/Dockerfile` or `CMS_E2E_POSTGRES_IMAGE`), roles.sql, six migration sets, rollback + re-apply of the newest migration per service, a concurrent-migration race proving a losing migrator rolls back cleanly, and the least-privilege role contract. **mTLS** (`mtls-live.sh`): ephemeral test CA, 8 distinct 24h identities with SANs, real TLS handshake between bank and auth verified against the CA, and a certificate from another CA refused. **Valkey** (`valkey-live.sh`): ephemeral container from the compose-pinned image with `deploy/valkey/valkey.conf`, RESP checks of maxmemory-policy and every namespace TTL. **NATS** (`nats-live.sh`): ephemeral JetStream container with `deploy/nats/nats.conf`, all 7 streams created through the JetStream API and one header-carrying publish per stream. **Garage** (`garage-live.sh`): ephemeral container from the compose-pinned image with `deploy/garage/garage.toml`, single-node layout, scratch bucket/key, SigV4 PUT/GET SHA-256 round-trip, unsigned GET refused. Containers use unique names, bind loopback ports only, and are removed on exit; `CMS_E2E_ALLOW_PULL=1` lets a driver pull its pinned image. |
| `bench/` | `run.sh --static-only` runs `check.ts`: `thresholds.json` and both k6 scripts carry the backend-spec numbers (100 VUs for 30m, read p95 <= 50 ms / p99 <= 120 ms, submit ACK p99 <= 250 ms, error rate < 0.1%), both scripts parse, and `run.sh` keeps the k6 pin gate. | `run.sh` refuses any k6 CLI whose `version` is not the `pins.json` version (`bench REFUSED: k6 ... reports <v>; pins.json requires 2.4.0`, exit 2), then runs `bench-read.js` and `bench-submit.js`. Needs `BASE_URL`, `TOKEN`, `TASK_ID`. A breached threshold is k6 exit 99 and wrapper exit 1. Each run writes to its own `build/bench/<utc>-<pid>/` directory. `--smoke` uses 5 VUs for 30s; thresholds stay the spec thresholds. |
| `supply-chain/` | `check-supply-chain.sh` runs `check.ts`: every compose image is `@sha256:` pinned; `pins.json` has a status and evidence for every ADR 0085 artifact (`pinned-in-tree`, `pinned-release`, or `approved-release-not-in-tree` which must also be documented as "not yet pinned" in `docs/dependencies.md`); digest/version payloads and https checked dates must match; the committed CycloneDX 1.6 and SPDX 2.3 SBOMs are byte-identical to `generate-sbom.ts` output; and `trivy.yaml` configures vuln+secret+misconfig at HIGH/CRITICAL with exit-code 1 and `ignore-unfixed`. | `trivy-scan.sh` runs the pinned Trivy `0.66.0@sha256:0869...` image (or a 0.66.0 binary, pulling the pinned image when docker is present): pass 1 is `trivy fs --scanners vuln,secret --severity HIGH,CRITICAL --exit-code 1` over the target tree (fixable CVEs and secrets), and pass 2 is `trivy config --severity MEDIUM,HIGH,CRITICAL --exit-code 1 deploy/` (deployment hardening, same scope as `tools/security-scan.sh`). The wrapper supplies both scanner selections explicitly on the command line, overriding the defaults recorded in `trivy.yaml`. A scanner that cannot run exits 77, a finding exits 1. `--sbom-out DIR` also writes Trivy's CycloneDX and SPDX JSON (`trivy fs --format cyclonedx|spdx-json`). |

## SBOM

```bash
bun run tools/bench/supply-chain/generate-sbom.ts --write
bun run tools/bench/supply-chain/generate-sbom.ts --check
```

The SBOM is deterministic (no timestamp, sorted components) so `--check` is a byte comparison. It covers
every digest-pinned image in `deploy/docker-compose.yml`, every `FROM` base image in the repository's
Dockerfiles, and the pins in `pins.json`. Every image repository needs a licence in `pins.json
image_licenses`; the generator fails on a missing licence instead of emitting a null. A changed compose
digest, Dockerfile base image or pin makes the committed SBOM stale and the gate fails by name.

## Falsification

Each harness has a falsification gate in `tools/falsify/cases/`: `security-matrix`, `e2e`, `bench`,
`supply-chain`, and `deploy` (82 cases covering the t7 deployment repairs: Caddy bouncer+appsec wiring,
per-service step-ca identities and issuance, obs-guard startup wiring and profile routing, Garage meta
backup, backup health markers, time-based WAL-G retention, real PITR restore drill, non-root tmpfs,
roles.sql bootstrap, WAL-G install dedupe, healthchecks and network isolation).

```bash
bun tools/falsify/runner.ts security-matrix
bun tools/falsify/runner.ts e2e
bun tools/falsify/runner.ts bench
bun tools/falsify/runner.ts supply-chain
bun tools/falsify/runner.ts deploy
```

## CI behaviour for the live proof

- The live security matrix runs in its own `live-security-matrix` job. On a GitHub-hosted runner (the
  default `ubuntu-latest`) the job runs `tools/bench/security-matrix/ci-runner.sh`: it builds the pinned
  runner image (GCC 16.2.0 base by digest from `deploy/runner/Dockerfile`, the five toolchains, nsjail 3.4
  at its commit-pinned source with the bundled Kafel, and bun 1.3.14) and runs
  `tools/bench/security-matrix/run.sh` inside an ephemeral `docker run --privileged --cgroupns=host`
  container, because the hosted runner has no nsjail and no delegated cgroup v2 hierarchy. When the
  repository variable `CMS_LIVE_MATRIX_RUNNER` selects a self-hosted nsjail-capable runner, the job runs
  `run.sh` natively on that host instead. Either path turns exit 77 into an explicit
  `::error::security matrix BLOCKED (not pass)` and exit 1 — a missing prerequisite is never greenwashed
  into a skipped success.
- The k6 load/soak benchmark stays operator-run against a deployed stack (pinned k6 2.4.0 plus
  `BASE_URL`, `TOKEN`, `TASK_ID`); CI prints that prerequisite as a notice while the static threshold
  contract and its falsifier run on every push.

## Blocked prerequisites on the build runner

| Piece | Prerequisite absent on the current build runner |
|---|---|
| security matrix live cells | `nsjail` v3.4 (or `NSJAIL_BIN`), writable cgroup v2 (cpu/memory/pids), unprivileged user namespaces (`unshare -Urn`), `gcc`/`g++`/`python3`/`javac`+`java`/`rustc`; hosted runners get them from `ci-runner.sh`'s `--privileged --cgroupns=host` container, otherwise point `CMS_LIVE_MATRIX_RUNNER` at a self-hosted runner |
| k6 benchmarks | the pinned k6 2.4.0 CLI and a running deployment (`BASE_URL`, `TOKEN`, `TASK_ID`) |
| mTLS / Valkey / NATS / Garage live drivers | docker with registry access (or locally loaded pinned images) and `openssl`; PostgreSQL also needs the pinned postgres image or server binaries; none are counted as passed without them |

When the matrix runs in a scratch container with `--privileged --cgroupns=host`, nsjail creates transient
`NSJAIL.<pid>` cgroups in the host root. A few empty ones can remain after a killed cell and can be removed
with `rmdir`; run one matrix container at a time because the names come from the container's pid
namespace.
