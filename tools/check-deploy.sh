#!/usr/bin/env bash
# Deployment gate for the single-server contract (ADRs 0084-0092).
#
# All deploy inputs are read from DEPLOY_DIR (default: <repo>/deploy), so a staged tree with a
# planted defect is judged on the staged files. Docker is required: the real compose files must
# interpolate and validate. python3 stdlib is used for structured checks; no network is touched.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
deploy="${DEPLOY_DIR:-$repo/deploy}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

fail() { printf 'deploy gate FAILED: %s\n' "$*" >&2; exit 1; }
note() { printf '  %s\n' "$*"; }

command -v docker >/dev/null 2>&1 || fail "docker is required (the gate validates the real compose config)"
command -v python3 >/dev/null 2>&1 || fail "python3 is required (structured deploy contract checks)"
[ -f "$deploy/docker-compose.yml" ] || fail "no docker-compose.yml in $deploy"
[ -f "$deploy/docker-compose.apm.yml" ] || fail "no docker-compose.apm.yml in $deploy"
[ -f "$deploy/docker-compose.dev.yml" ] || fail "no docker-compose.dev.yml in $deploy"
[ -f "$deploy/.env.example" ] || fail "no .env.example in $deploy"
[ -f "$deploy/obs-guard.sh" ] || fail "no obs-guard.sh in $deploy"

# ── 1. observability guard matrix (deploy/obs-guard.sh) ─────────────────────────────────────────
run_guard() {
  local profiles="$1" env_name="$2"
  env -u COMPOSE_PROFILES -u DEPLOYMENT_ENV \
    COMPOSE_PROFILES="$profiles" DEPLOYMENT_ENV="$env_name" \
    bash "$deploy/obs-guard.sh" 2>&1
}

note "observability profile guard"
run_guard "obs-lean" "production" >/dev/null \
  || fail "obs-guard rejected the single obs-lean profile in production"
run_guard "obs-apm" "production" >/dev/null \
  || fail "obs-guard rejected the single obs-apm profile in production"
run_guard "obs-lean,bootstrap" "production" >/dev/null \
  || fail "obs-guard rejected obs-lean,bootstrap in production"
run_guard "obs-apm,bootstrap" "production" >/dev/null \
  || fail "obs-guard rejected obs-apm,bootstrap in production"
run_guard "bootstrap" "staging" >/dev/null \
  || fail "obs-guard rejected bootstrap-only profile outside production"
run_guard "" "staging" >/dev/null \
  || fail "obs-guard rejected an empty profile outside production"

expect_guard_refusal() {
  local profiles="$1" env_name="$2" expected="$3" label="$4" out rc
  set +e
  out="$(run_guard "$profiles" "$env_name")"
  rc=$?
  set -e
  [ "$rc" -ne 0 ] || fail "obs-guard accepted $label"
  grep -Fq -- "$expected" <<<"$out" || fail "obs-guard refusal for $label is missing: $expected"
  note "obs-guard: $label refused: $expected"
}
expect_guard_refusal "obs-lean obs-apm" "production" \
  "obs-guard: both obs-lean and obs-apm are enabled; choose exactly one" "both profiles"
expect_guard_refusal "" "production" \
  "obs-guard: COMPOSE_PROFILES is empty in production; set obs-lean or obs-apm" "empty profile in production"
expect_guard_refusal "bootstrap" "production" \
  "obs-guard: COMPOSE_PROFILES is empty in production; set obs-lean or obs-apm" "bootstrap-only in production"
expect_guard_refusal "obs-unknown" "production" \
  "obs-guard: unknown COMPOSE_PROFILES entry 'obs-unknown'; allowed profiles are obs-lean and obs-apm" "unknown profile"

example_profiles="$(sed -n 's/^COMPOSE_PROFILES=//p' "$deploy/.env.example" | head -1)"
run_guard "$example_profiles" "production" >/dev/null \
  || fail "deploy/.env.example does not select exactly one valid observability profile"

# ── 2. render a throwaway env file and validate base, APM overlay, and dev overlay ──────────────
python3 - "$deploy/.env.example" "$work/test.env" <<'PY'
import sys
from pathlib import Path

example = Path(sys.argv[1]).read_text().splitlines()
out = []
for line in example:
    stripped = line.strip()
    if not stripped or stripped.startswith("#") or "=" not in stripped:
        continue
    key, value = stripped.split("=", 1)
    if value == "":
        value = "gate-" + key.lower().replace("_", "-")
    out.append(f"{key}={value}")
Path(sys.argv[2]).write_text("\n".join(out) + "\n")
PY

compose_base() {
  docker compose -p cms-deploy-gate --env-file "$work/test.env" -f "$deploy/docker-compose.yml" "$@"
}

compose_with_apm() {
  docker compose -p cms-deploy-gate --env-file "$work/test.env" \
    -f "$deploy/docker-compose.yml" -f "$deploy/docker-compose.apm.yml" "$@"
}

compose_with_dev() {
  docker compose -p cms-deploy-gate --env-file "$work/test.env" \
    -f "$deploy/docker-compose.yml" -f "$deploy/docker-compose.dev.yml" "$@"
}

note "compose config validates for base, obs-apm overlay, dev overlay, and bootstrap"
compose_base --profile obs-lean config -q || fail "base compose config is invalid for obs-lean"
compose_base --profile bootstrap config -q || fail "base compose config is invalid for bootstrap"
compose_base --profile obs-lean --profile bootstrap config --format json > "$work/base-config.json" \
  || fail "base compose config could not be rendered"
compose_with_apm --profile obs-apm config -q || fail "obs-apm overlay config is invalid"
compose_with_apm --profile obs-lean --profile obs-apm --profile bootstrap config --format json > "$work/config.json" \
  || fail "combined base + obs-apm compose config could not be rendered"
compose_with_dev --profile obs-lean config -q || fail "dev overlay config is invalid"

# ── 3. static contract assertions over the rendered configs and the deploy tree ─────────────────
python3 - "$work/base-config.json" "$work/config.json" "$deploy" "$repo" <<'PY'
import json
import re
import sys
from pathlib import Path
from urllib.parse import urlparse

base_config = json.loads(Path(sys.argv[1]).read_text())
config = json.loads(Path(sys.argv[2]).read_text())
deploy = Path(sys.argv[3])
repo = Path(sys.argv[4])


def fail(message):
    print(f"deploy gate FAILED: {message}", file=sys.stderr)
    sys.exit(1)


def note(message):
    print(f"  {message}")


def read(rel):
    path = deploy / rel
    if not path.is_file():
        fail(f"missing required deploy file: {rel}")
    return path.read_text()


def block_after(text, header):
    start = text.find(header)
    if start < 0:
        return ""
    brace = text.find("{", start)
    depth = 0
    for index in range(brace, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[brace + 1:index]
    return ""


def code_only(text):
    return "\n".join(line for line in text.splitlines() if not line.lstrip().startswith("#"))


def pipeline_block(text, signal):
    lines = text.splitlines()
    in_pipelines = False
    collecting = False
    block = []
    for line in lines:
        stripped = line.strip()
        indent = len(line) - len(line.lstrip(" "))
        if not in_pipelines:
            if stripped == "pipelines:":
                in_pipelines = True
            continue
        if stripped and indent <= 2:
            break
        if not collecting:
            if re.match(r"^    " + re.escape(signal) + r":\s*$", line):
                collecting = True
            continue
        if stripped and indent <= 4:
            break
        block.append(line)
    return "\n".join(block)


def pipeline_routes(text, signal, exporter):
    block = pipeline_block(text, signal)
    if not block:
        return False
    return bool(re.search(r"exporters:\s*\[[^\]]*" + re.escape(exporter) + r"[^\]]*\]", block))


def has_healthcheck(name):
    return bool((services.get(name) or {}).get("healthcheck"))


def memory_bytes(name):
    memory = ((services.get(name) or {}).get("deploy") or {}).get("resources", {}).get("limits", {}).get("memory")
    return int(memory) if memory is not None else 0


def secret_sources(name):
    return {item.get("source") for item in (services[name].get("secrets") or []) if isinstance(item, dict)}


def tmpfs_entries(svc):
    entries = svc.get("tmpfs") or []
    if isinstance(entries, str):
        entries = [entries]
    out = []
    for entry in entries:
        if isinstance(entry, dict):
            out.append((str(entry.get("target", "")), str(entry.get("mode", ""))))
        else:
            text = str(entry)
            target, _, rest = text.partition(":")
            mode = ""
            for part in rest.split(","):
                if part.startswith("mode="):
                    mode = part.split("=", 1)[1]
            out.append((target, mode))
    return out


def caps_of(svc):
    value = svc.get("cap_add") or []
    if isinstance(value, str):
        return {part for part in re.split(r"[,\s]+", value) if part}
    return set(value)


def has_no_new_privileges(svc):
    return any("no-new-privileges:true" in str(item) for item in (svc.get("security_opt") or []))


base_services = base_config.get("services", {})
services = config.get("services", {})

required_files = [
    "docker-compose.yml",
    "docker-compose.apm.yml",
    "docker-compose.dev.yml",
    ".env.example",
    "obs-guard.sh",
    "Caddyfile",
    "edge-exemptions.json",
    "observability.json",
    "README.md",
    "backup/contract.json",
    "backup/Dockerfile",
    "backup/run.sh",
    "backup/wal-mirror.sh",
    "backup/restic-garage.sh",
    "backup/restic-prune.sh",
    "backup/wal-g-basebackup.sh",
    "backup/restore-drill.sh",
    "backup/health.sh",
    "backup/cms-restore-drill.timer",
    "backup/cms-restore-drill.service",
    "step-ca/claims.json",
    "step-ca/init.sh",
    "step-ca/issue-certs.sh",
    "garage/garage.toml",
    "garage-tls/Dockerfile",
    "garage-tls/Caddyfile",
    "llm-egress-proxy/Dockerfile",
    "llm-egress-proxy/proxy.py",
    "stack-init/Dockerfile",
    "stack-init/init.sh",
    "stack-init/nats_bootstrap.py",
    "nsjail/judge-runner-seccomp.json",
    "valkey/valkey.conf",
    "nats/nats.conf",
    "nats/streams.json",
    "postgres/postgresql.conf",
    "postgres/pg_hba.conf",
    "postgres/Dockerfile",
    "postgres/bootstrap.sh",
    "postgres/roles.sql",
    "walg/install-walg.sh",
    "otel/collector-lean.yaml",
    "otel/collector-apm.yaml",
    "obs-apm/retention.yaml",
    "obs-apm/retention.sql",
    "obs-apm/apply-retention.sh",
    "obs-apm/signoz-otel-collector.yaml",
    "services/Dockerfile",
    "services/targets.json",
    "services/entrypoint.sh",
]
for rel in required_files:
    if not (deploy / rel).is_file():
        fail(f"missing required deploy file: {rel}")
if (deploy / "step-ca" / "ca.json").exists():
    fail("step-ca config tracks placeholder key material in deploy/step-ca/ca.json")
if not (repo / "scripts" / "dev-bootstrap.sh").is_file():
    fail("missing scripts/dev-bootstrap.sh")
makefile_text = (repo / "Makefile").read_text()
if "dev-up:" not in makefile_text:
    fail("Makefile does not define dev-up target")
note("required deploy files, dev-bootstrap.sh, and Makefile dev-up present")

compose_raw = read("docker-compose.yml")
apm_raw = read("docker-compose.apm.yml")
apm_services = [
    "otel-collector-apm", "signoz", "clickhouse", "signoz-otel-collector",
    "signoz-retention", "signoz-schema-migrator",
]
for name in apm_services:
    if re.search(rf"^  {re.escape(name)}:\s*$", compose_raw, re.M):
        fail(f"obs-apm service {name} must live in deploy/docker-compose.apm.yml, not docker-compose.yml")
    if name not in services:
        fail(f"obs-apm service {name} is missing from docker-compose.apm.yml")

required_services = [
    "proxy", "crowdsec", "step-ca", "step-ca-issuer", "garage", "garage-tls", "valkey", "nats",
    "stack-init", "database", "db-bootstrap", "obs-guard", "backup", "llm-egress-proxy",
    "gateway", "auth", "control", "bank", "classroom", "submission",
    "judge-broker", "judge-runner", "generator",
    "otel-collector-lean", "victoriametrics", "victorialogs", "victoriatraces", "grafana",
] + apm_services
for name in required_services:
    if name not in services:
        fail(f"service {name} is missing from rendered compose config")
if "judge" in services:
    fail("monolithic judge service must be split into judge-broker and judge-runner")
note("single-server topology services present (obs-apm isolated in overlay, judge split)")

# ── image pinning and zero docker.sock ──────────────────────────────────────────────────────────
DIGEST = re.compile(r"[^\s]+@sha256:[0-9a-f]{64}")
for name, svc in services.items():
    image = svc.get("image")
    build = svc.get("build")
    if image is not None:
        if not DIGEST.fullmatch(str(image)):
            fail(f"image for {name} is not pinned by digest ({image})")
    if build:
        context = Path(str(build.get("context", deploy)))
        dockerfile = Path(str(build.get("dockerfile", "Dockerfile")))
        path = dockerfile if dockerfile.is_absolute() else context / dockerfile
        if not path.is_file():
            fail(f"service {name} build Dockerfile is missing: {path}")
        lines = [line.strip() for line in path.read_text().splitlines() if line.strip().upper().startswith("FROM ")]
        if not lines:
            fail(f"service {name} build Dockerfile has no FROM line: {path}")
        for line in lines:
            # Stage aliases (FROM deps-base, FROM runtime-slim) inherit a pinned root stage.
            base_ref = line.split()[1]
            if base_ref in {"deps-base", "deps-generator", "deps-nsjail", "builder", "builder-generator", "runtime-slim", "runtime-judge", "runtime-generator"}:
                continue
            if "@sha256:" not in base_ref:
                fail(f"service {name} build Dockerfile has an unpinned FROM line: {line}")
    elif image is None:
        fail(f"service {name} has neither a digest-pinned image nor a build section")

compose_raw = read("docker-compose.yml")
apm_raw = read("docker-compose.apm.yml")
for raw in (compose_raw, apm_raw):
    if "docker.sock" in raw:
        fail("a service mounts docker.sock; zero docker.sock is the contract")
for path in [
    deploy / "proxy" / "Dockerfile",
    deploy / "garage-tls" / "Dockerfile",
    deploy / "llm-egress-proxy" / "Dockerfile",
    deploy / "stack-init" / "Dockerfile",
    deploy / "postgres" / "Dockerfile",
    deploy / "backup" / "Dockerfile",
    deploy / "services" / "Dockerfile",
]:
    if path.is_file() and "docker.sock" in path.read_text():
        fail(f"{path.name} references docker.sock")
note("every image is digest-pinned or built from a digest-pinned base; zero docker.sock")

# ── hardening, limits, tmpfs writability, healthchecks, depends_on ──────────────────────────────
ALLOWED_CAPS = {
    "judge-runner": {"SYS_ADMIN", "SYS_CHROOT", "SETUID", "SETGID", "CHOWN", "DAC_OVERRIDE", "FOWNER", "SETFCAP"},
    "valkey": {"SETUID", "SETGID", "CHOWN"},
}

for name, svc in services.items():
    if svc.get("read_only") is not True:
        fail(f"{name} does not set read_only: true")
    dropped = svc.get("cap_drop") or []
    if isinstance(dropped, str):
        dropped = re.split(r"[,\s]+", dropped)
    if "ALL" not in dropped:
        fail(f"{name} does not drop every capability (cap_drop: ALL)")
    if not has_no_new_privileges(svc):
        fail(f"{name} does not set no-new-privileges:true")
    expected = ALLOWED_CAPS.get(name, set())
    actual = caps_of(svc)
    for extra in sorted(actual - expected):
        fail(f"{name} adds back unexpected capability: {extra}")
    for missing in sorted(expected - actual):
        fail(f"{name} does not add back the capability its job needs: {missing}")
    limits = ((svc.get("deploy") or {}).get("resources") or {}).get("limits") or {}
    if "memory" not in limits:
        fail(f"{name} sets no memory limit")
    if "cpus" not in limits:
        fail(f"{name} sets no CPU limit")
    if "pids" not in limits:
        fail(f"{name} sets no process limit")
    for target, mode in tmpfs_entries(svc):
        if target == "/run/cmslearn" and mode not in ("1777", "0o1777"):
            fail(f"{name} tmpfs /run/cmslearn is not writable by the non-root service user")

# Postgres memory limit alignment (ADR 0091/0092)
if memory_bytes("database") < 2048 * 1024 * 1024:
    fail(f"database memory limit ({memory_bytes('database')} bytes) must be >= 2048m")

required_health = [
    "proxy", "crowdsec", "step-ca", "step-ca-issuer", "garage", "garage-tls", "valkey", "nats",
    "database", "backup", "llm-egress-proxy", "gateway", "auth", "control", "bank", "classroom",
    "submission", "judge-broker", "judge-runner", "generator",
    "victoriametrics", "victorialogs", "victoriatraces", "grafana", "signoz", "clickhouse",
    "otel-collector-lean", "otel-collector-apm", "signoz-otel-collector",
]
for name in required_health:
    if not has_healthcheck(name):
        fail(f"{name} has no healthcheck")
for name, svc in services.items():
    for target, spec in (svc.get("depends_on") or {}).items():
        if target == "obs-guard":
            continue
        condition = (spec or {}).get("condition", "service_started")
        if condition == "service_started" and has_healthcheck(target):
            fail(f"{name} depends on {target} with service_started even though {target} has a healthcheck")
    if name != "obs-guard":
        guard = (svc.get("depends_on") or {}).get("obs-guard")
        if not isinstance(guard, dict) or guard.get("condition") != "service_completed_successfully":
            fail(f"{name} does not wait for obs-guard (condition service_completed_successfully)")
if services["obs-guard"].get("restart") not in ("no", False):
    fail("obs-guard must exit without restart so a bad profile aborts startup")
note("every service is hardened, limited, non-root safe, healthchecked, gated by obs-guard, and Postgres >= 2048m")

# ── ADR 0086: 3-tier Dockerfile, split judge, llm-egress-proxy ─────────────────────────────────
services_df = read("services/Dockerfile")
for stage in ("deps-base", "deps-generator", "deps-nsjail", "builder", "builder-generator", "runtime-slim", "runtime-judge", "runtime-generator"):
    if f"AS {stage}" not in services_df:
        fail(f"services/Dockerfile is missing stage {stage}")
if re.search(r"^\s*COPY\s+\.\s+\.\s*$", services_df, re.M):
    fail("services/Dockerfile must not run COPY . . (breaks deps-base caching)")
if "nats.c" not in services_df or "sha256sum -c -" not in services_df:
    fail("services/Dockerfile deps-base does not install checksum-verified nats.c")
if "-static-libstdc++ -static-libgcc" not in services_df:
    fail("services/Dockerfile does not link -static-libstdc++ -static-libgcc")
if "FROM debian:trixie-slim@sha256:" not in services_df:
    fail("services/Dockerfile runtime-slim is not based on digest-pinned debian:trixie-slim")

slim_block = services_df.split("AS runtime-slim", 1)[1].split("AS runtime-judge", 1)[0]
for forbidden in ("g++", "rustc", "openjdk", "pypy3", "/usr/sbin/nsjail"):
    if forbidden in slim_block:
        fail(f"runtime-slim must not ship {forbidden}")

targets_manifest = json.loads(read("services/targets.json")).get("services", {})
app_services = ["gateway", "auth", "control", "bank", "classroom", "submission", "judge", "generator"]
if sorted(targets_manifest.keys()) != sorted(app_services):
    fail("services/targets.json does not declare all eight services")
for svc in app_services:
    entry = targets_manifest.get(svc, {})
    target = entry.get("target", "")
    binary = entry.get("binary", "")
    if f"target={target}" not in services_df or f"bin={binary}" not in services_df:
        fail(f"services/Dockerfile does not build the real target {target} for {svc}")

for name in ("gateway", "auth", "control", "bank", "classroom", "submission", "judge-broker"):
    if (services[name].get("build") or {}).get("target") != "runtime-slim":
        fail(f"{name} must build target runtime-slim")
if (services["judge-runner"].get("build") or {}).get("target") != "runtime-judge":
    fail("judge-runner must build target runtime-judge")
if (services["generator"].get("build") or {}).get("target") != "runtime-generator":
    fail("generator must build target runtime-generator")

judge_broker = services["judge-broker"]
judge_runner = services["judge-runner"]
if str(judge_broker.get("user", "")) != "10001:10001":
    fail("judge-broker must run as user 10001:10001")
if caps_of(judge_broker):
    fail("judge-broker must not add any capabilities")
if "judge_ro_s3_access_key_id" not in secret_sources("judge-broker") or "judge_ro_s3_secret_access_key" not in secret_sources("judge-broker"):
    fail("judge-broker must mount the read-only judge-ro Garage key")
if "walg_writer_s3_access_key_id" in secret_sources("judge-broker") or "bank_rw_s3_access_key_id" in secret_sources("judge-broker"):
    fail("judge-broker must not mount write-capable or WAL-G S3 keys")
if judge_runner.get("network_mode") != "none":
    fail("judge-runner must set network_mode: none")
if "NET_ADMIN" in caps_of(judge_runner):
    fail("judge-runner must not add NET_ADMIN")
runner_sec = [str(item) for item in (judge_runner.get("security_opt") or [])]
if any("seccomp:unconfined" in item for item in runner_sec):
    fail("judge-runner must not set seccomp:unconfined")
if not any(item.startswith("seccomp=") for item in runner_sec):
    fail("judge-runner must set a tailored seccomp profile")
if judge_runner.get("cgroup") == "host":
    fail("judge-runner must not set cgroup: host")
runner_mounts = {v.get("target"): v for v in (judge_runner.get("volumes") or []) if isinstance(v, dict)}
if "/sys/fs/cgroup/cms-judge" not in runner_mounts or "/sys/fs/cgroup" in runner_mounts:
    fail("judge-runner must mount only the delegated /sys/fs/cgroup/cms-judge subtree")
if judge_runner.get("secrets"):
    fail("judge-runner must hold zero secrets")
runner_env = judge_runner.get("environment") or {}
for bad_key in ("CMS_NATS_URL", "CMS_S3_ENDPOINT", "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY", "DATABASE_URL", "PGPASSFILE"):
    if bad_key in runner_env:
        fail(f"judge-runner must not hold {bad_key}")
if str(runner_env.get("CMS_JUDGE_ROLE", "")) != "runner" or str((judge_broker.get("environment") or {}).get("CMS_JUDGE_ROLE", "")) != "broker":
    fail("judge-broker/judge-runner must set CMS_JUDGE_ROLE to broker/runner")
if str(runner_env.get("CMS_JUDGE_CGROUP_ROOT", "")) != "/sys/fs/cgroup/cms-judge":
    fail("judge-runner CMS_JUDGE_CGROUP_ROOT must be /sys/fs/cgroup/cms-judge")
if "/var/lib/cms-learn/work" not in runner_mounts or "/etc/cms-learn/nsjail" not in runner_mounts:
    fail("judge-runner must mount shared judge-work and read-only nsjail config")
if runner_mounts["/etc/cms-learn/nsjail"].get("read_only") is not True:
    fail("judge-runner must mount nsjail config read-only")
runner_seccomp = json.loads(read("nsjail/judge-runner-seccomp.json"))
if runner_seccomp.get("defaultAction") != "SCMP_ACT_ERRNO":
    fail("judge-runner-seccomp.json must default-deny with SCMP_ACT_ERRNO")
for blocked_sys in ("kexec_load", "init_module", "finit_module", "ptrace", "bpf"):
    if any(blocked_sys in group.get("names", []) for group in runner_seccomp.get("syscalls", [])):
        fail(f"judge-runner-seccomp.json must not allow {blocked_sys}")

# ── network segmentation ────────────────────────────────────────────────────────────────────────
ports_seen = {}
for name, svc in services.items():
    for port in svc.get("ports") or []:
        if isinstance(port, dict):
            published = str(port.get("published", ""))
            host_ip = port.get("host_ip")
        else:
            published = str(port)
            host_ip = None
        ports_seen.setdefault(name, set()).add(published)
        if name != "proxy" and host_ip not in ("127.0.0.1", "::1"):
            fail(f"only proxy may publish a public port ({name} publishes {published})")
for needed in ("80", "443"):
    if needed not in ports_seen.get("proxy", set()):
        fail(f"proxy does not publish port {needed}")

networks = config.get("networks", {})
if "internal" in networks:
    fail("legacy flat internal network must be replaced by segmented networks")
for net_name in ("app-net", "data-net", "garage-net", "judge-net", "llm-link", "obs-net"):
    if (networks.get(net_name) or {}).get("internal") is not True:
        fail(f"network {net_name} is not marked internal: true")
if set((services["gateway"].get("networks") or {}).keys()) != {"edge", "app-net"}:
    fail("gateway must sit strictly on edge and app-net")
if set((services["database"].get("networks") or {}).keys()) != {"data-net"}:
    fail("database must sit strictly on data-net with zero egress")
if set((services["garage"].get("networks") or {}).keys()) != {"garage-net"}:
    fail("garage must sit strictly on garage-net (cleartext S3 isolated from apps)")
if set((judge_broker.get("networks") or {}).keys()) != {"judge-net", "data-net", "obs-net"}:
    fail("judge-broker must stay on judge-net, data-net, and obs-net only (no egress)")
if set((services["generator"].get("networks") or {}).keys()) != {"app-net", "data-net", "llm-link", "obs-net"}:
    fail("generator must be internal-only with zero egress (use llm-egress-proxy)")
if set((services["llm-egress-proxy"].get("networks") or {}).keys()) != {"llm-link", "egress"}:
    fail("llm-egress-proxy must sit strictly on llm-link and egress")
if services["llm-egress-proxy"].get("secrets"):
    fail("llm-egress-proxy must hold zero secrets")
if "is_global" not in read("llm-egress-proxy/proxy.py"):
    fail("llm-egress-proxy/proxy.py must enforce post-DNS is_global public-IP filtering")
if (services["generator"].get("environment") or {}).get("HTTPS_PROXY") != "http://llm-egress-proxy:3128":
    fail("generator must route HTTPS egress through llm-egress-proxy:3128")
for name in ("gateway", "judge-broker", "judge-runner"):
    svc = services[name]
    env = svc.get("environment") or {}
    bad = [key for key in env if key in ("DATABASE_URL", "PGPASSWORD", "PGPASSFILE")]
    bad += [key for key in env if key.startswith("CMS_DB_") or key.endswith("_DB_PASSWORD")]
    if bad:
        fail(f"{name} holds database credentials")
if services["gateway"].get("secrets"):
    fail("gateway must hold zero secrets")
note("3-tier Dockerfile, split judge-broker/runner, llm-egress-proxy, and segmented networks verified")

# ── step-ca: rootless issuer, root_ca.crt only, atomic symlink swap ─────────────────────────────
claims = json.loads(read("step-ca/claims.json"))
leaf = int(claims.get("leaf_ttl_hours", 0))
renew = int(claims.get("renew_interval_hours", 999))
declared = claims.get("claims", {})
if leaf != 24 or declared.get("defaultTLSCertDuration") != "24h" or declared.get("maxTLSCertDuration") != "24h":
    fail("step-ca leaf certificates are not 24h (claims.json default/max TLSCertDuration)")
if renew >= leaf or renew <= 0:
    fail("step-ca renewal interval does not run before the 24h leaf expiry")
identities = claims.get("services", {})
if sorted(identities.keys()) != sorted(app_services) or len(set(identities.values())) != len(app_services):
    fail("step-ca identities are not one unique identity per service")

for path in (deploy / "step-ca").rglob("*"):
    if path.is_file():
        text = path.read_text()
        if "generated-by-step-ca-init" in text or '"kty"' in text or '"encryptedKey"' in text:
            fail("step-ca config tracks placeholder key material")

init_script = read("step-ca/init.sh")
if "step ca init" not in init_script or "step ca provisioner update" not in init_script:
    fail("step-ca bootstrap does not initialize the CA config and 24h provisioner claims")
if "--x509-default-dur 24h" not in init_script or "--x509-max-dur 24h" not in init_script:
    fail("step-ca bootstrap does not set 24h provisioner claims")
if "ROOT_EXPORT_DIR" not in init_script or "root_ca.crt" not in init_script:
    fail("step-ca bootstrap does not export public root_ca.crt for rootless issuer")
if "exec step-ca" not in init_script:
    fail("step-ca bootstrap does not start step-ca")
update_part = init_script.split("step ca provisioner update", 1)[-1]
if "--provisioner-password-file" in update_part:
    fail("step-ca bootstrap uses a nonexistent provisioner update flag")
if '--ca-config "$CA_CONFIG"' not in update_part:
    fail("step-ca bootstrap does not pass --ca-config to provisioner update")

issuer = services["step-ca-issuer"]
if str(issuer.get("user", "")) != "10001:10001":
    fail("step-ca-issuer must run rootless as 10001:10001")
issuer_sources = {v.get("source") for v in (issuer.get("volumes") or []) if isinstance(v, dict)}
if "step-ca-data" in issuer_sources:
    fail("step-ca-issuer must not mount step-ca-data (only root_ca.crt)")
if "step-ca-root" not in issuer_sources:
    fail("step-ca-issuer must mount step-ca-root read-only")

issue_script = read("step-ca/issue-certs.sh")
issue_code = code_only(issue_script)
if "step ca certificate" not in issue_code or "--not-after 24h" not in issue_code or "sleep" not in issue_code:
    fail("no certificate issuance/renewal loop for per-service identities")
if 'issue_one "$service" "cms-${service}" ||' in issue_code:
    fail("issue-certs.sh masks issuance failures instead of aborting")
if "chown -R" in issue_code:
    fail("rootless issue-certs.sh must not invoke chown -R")
if "mv -Tf" not in issue_code or "ln -sfn" not in issue_code:
    fail("issue-certs.sh must activate renewed certs with an atomic symlink swap (mv -Tf)")
if "/var/lib/step" in issue_script:
    fail("issue-certs.sh uses the wrong step-ca home path")

cert_holders = [
    ("gateway", "cms-gateway"), ("auth", "cms-auth"), ("control", "cms-control"),
    ("bank", "cms-bank"), ("classroom", "cms-classroom"), ("submission", "cms-submission"),
    ("judge-broker", "cms-judge"), ("generator", "cms-generator"),
]
seen_cert_vols = []
for svc, expected_identity in cert_holders:
    env = services[svc].get("environment") or {}
    if env.get("CMS_MTLS_IDENTITY") != expected_identity:
        fail(f"{svc} does not declare its own mTLS identity ({expected_identity})")
    tls_mounts = [
        volume for volume in (services[svc].get("volumes") or [])
        if isinstance(volume, dict) and volume.get("target") == "/var/lib/cms-learn/tls"
    ]
    if not tls_mounts or not tls_mounts[0].get("read_only"):
        fail(f"{svc} does not mount its own step-ca leaf certificate volume read-only")
    expected_vol = f"step-ca-cert-{'judge' if svc == 'judge-broker' else svc}"
    if tls_mounts[0].get("source") != expected_vol:
        fail(f"{svc} does not mount its own step-ca leaf certificate volume (found {tls_mounts[0].get('source')})")
    seen_cert_vols.append(expected_vol)
if len(seen_cert_vols) != len(set(seen_cert_vols)):
    fail("shared step-ca leaf certificate volume across services")
note("rootless step-ca-issuer (10001:10001), root_ca.crt-only mount, and atomic symlink swap verified")

# ── edge: Caddy + direct-edge XFF lock + CrowdSec ───────────────────────────────────────────────
crowdsec_env = services["crowdsec"].get("environment") or {}
rules = str(crowdsec_env.get("APPSEC_RULES", ""))
if "crowdsecurity/crs" in rules:
    fail("crowdsec uses the unscoped crowdsecurity/crs rule set")
if "crowdsecurity/appsec-virtual-patching" not in rules:
    fail("crowdsec is not configured with crowdsecurity/appsec-virtual-patching")
appsec_config = read("crowdsec/appsec-config.yaml")
if "crowdsecurity/appsec-virtual-patching" not in appsec_config or "inband_rules" not in appsec_config:
    fail("crowdsec/appsec-config.yaml does not load crowdsecurity/appsec-virtual-patching in-band")
if "crowdsecurity/crs" in appsec_config:
    fail("crowdsec/appsec-config.yaml still references crowdsecurity/crs")
appsec_yaml = read("crowdsec/appsec.yaml")
if "listen_addr: 0.0.0.0:7422" not in appsec_yaml or "appsec_config: cms-learn/inband" not in appsec_yaml:
    fail("crowdsec/appsec.yaml does not wire the inline AppSec listener on 7422")

caddy = read("Caddyfile")
if "private_ranges" in caddy or "trusted_proxies" in caddy:
    fail("direct-edge Caddyfile must not trust private_ranges or blanket trusted_proxies (ADR 0092)")
if "appsec_max_timeout" in caddy:
    fail("Caddyfile uses an invalid crowdsec token: appsec_max_timeout")
for needle, message in [
    ("order crowdsec first", "Caddyfile does not order the crowdsec directive first"),
    ("order appsec after crowdsec", "Caddyfile does not order the appsec directive"),
    ("api_url http://crowdsec:8080", "Caddyfile does not point the bouncer at the CrowdSec LAPI"),
    ("appsec_url http://crowdsec:7422", "Caddyfile does not point AppSec at crowdsec:7422"),
    ("enable_hard_fails", "Caddyfile does not enable CrowdSec hard fails"),
    ("appsec_timeout 2s", "Caddyfile does not set the AppSec timeout (appsec_timeout)"),
    ("reverse_proxy gateway:8080", "Caddyfile does not route to the gateway"),
    ("header_up X-Forwarded-For {remote_host}", "Caddyfile does not overwrite X-Forwarded-For with {remote_host}"),
]:
    if needle not in caddy:
        fail(message)
if re.search(r"^\s*appsec_fail_open\b", caddy, re.M):
    fail("Caddyfile sets appsec_fail_open; AppSec body inspection must remain fail closed")
proxy_count = caddy.count("reverse_proxy gateway:8080")
xff_count = caddy.count("header_up X-Forwarded-For {remote_host}")
if xff_count < proxy_count:
    fail("not every reverse_proxy gateway:8080 block overwrites X-Forwarded-For with {remote_host}")
proxy_ip = ((services["proxy"].get("networks") or {}).get("edge") or {}).get("ipv4_address")
if not proxy_ip:
    fail("proxy must pin a static IP on edge so gateway can trust only Caddy")
gw_trusted = str((services["gateway"].get("environment") or {}).get("CMS_GATEWAY_TRUSTED_PROXIES", ""))
if gw_trusted != f"{proxy_ip}/32":
    fail(f"gateway CMS_GATEWAY_TRUSTED_PROXIES ({gw_trusted}) must be pinned to {proxy_ip}/32")

fallback = block_after(caddy, "\thandle {")
if not re.search(r"^\s*crowdsec\s*$", fallback, re.M):
    fail("the non-exempt Caddy handler does not apply the CrowdSec bouncer")
if not re.search(r"^\s*appsec\s*$", fallback, re.M):
    fail("the non-exempt Caddy handler never invokes the appsec directive")
hidden_pos = caddy.find("handle @hidden {")
fallback_pos = caddy.find("\thandle {")
if hidden_pos < 0 or "respond 404" not in block_after(caddy, "handle @hidden {") or hidden_pos > fallback_pos:
    fail("the hidden-path 404 handle is missing or shadowed by the catch-all")

exemptions = json.loads(read("edge-exemptions.json"))
if exemptions.get("appsec_rules") != "crowdsecurity/appsec-virtual-patching":
    fail("edge-exemptions.json does not name crowdsecurity/appsec-virtual-patching")
if exemptions.get("exempt_bouncer") is not True or exemptions.get("exempt_appsec") is not False:
    fail("edge-exemptions.json must keep the bouncer on and AppSec off for exempt routes")
for group in exemptions.get("exemptions", []):
    matcher = group.get("matcher", "")
    matcher_name = matcher if matcher.startswith("@") else "@" + matcher
    matcher_block = block_after(caddy, f"{matcher_name} {{")
    if not matcher_block:
        fail(f"exempt matcher {matcher_name} is missing from the Caddyfile")
    for route in group.get("routes", []):
        path = route.split(" ", 1)[1] if " " in route else route
        if path not in matcher_block:
            fail(f"exempt route {route} is not covered by the Caddyfile exemption matcher")
    handle_block = block_after(caddy, f"handle {matcher_name} {{")
    if not handle_block:
        fail(f"exempt route group {matcher_name} has no Caddy handle block")
    if not re.search(r"^\s*crowdsec\s*$", handle_block, re.M):
        fail(f"exempt route group {matcher_name} omits the CrowdSec bouncer")
    if re.search(r"^\s*appsec\s*$", handle_block, re.M):
        fail(f"exempt route group {matcher_name} still runs CrowdSec AppSec")
    cap = str(group.get("body_size_cap", ""))
    if not cap or f"max_size {cap}" not in handle_block:
        fail(f"exempt route group {matcher_name} lacks a compensating body-size cap ({cap})")
    zone = str(group.get("rate_limit_zone", ""))
    if not zone or f"zone {zone}" not in caddy:
        fail(f"exempt route group {matcher_name} lacks a per-IP rate limit")
    for field in ("mime_validation", "utf8_validation", "sanitization"):
        if not group.get(field):
            fail(f"exempt route group {matcher_name} lacks compensating {field}")
note("Caddy direct-edge XFF lock, pinned gateway proxy CIDR, CrowdSec bouncer/appsec, and exemptions verified")

# ── native data-plane TLS + per-bucket Garage keys + stack-init ─────────────────────────────────
garage_toml = read("garage/garage.toml")
if "[s3_api]" not in garage_toml or 'api_bind_addr = "[::]:3900"' not in garage_toml:
    fail("garage.toml does not configure the Garage S3 API on 3900")
if "replication_mode" in garage_toml:
    fail("garage.toml uses legacy replication_mode instead of replication_factor/consistency_mode")
if "replication_factor = 1" not in garage_toml or 'consistency_mode = "consistent"' not in garage_toml:
    fail("garage.toml does not configure replication_factor/consistency_mode for v2.1.0")
if 'metadata_snapshots_dir = "/var/lib/garage/snapshots"' not in garage_toml:
    fail("garage.toml does not set metadata_snapshots_dir to a writable path")
if str(services["garage"].get("user", "")) != "1001:1001":
    fail("garage does not run as uid 1001:1001; its 0600 secret files are owned by that uid")
garage_health = [str(part) for part in ((services["garage"].get("healthcheck") or {}).get("test") or [])]
if garage_health != ["CMD", "/garage", "-c", "/etc/garage/garage.toml", "status"]:
    fail("garage healthcheck does not exec /garage status without a shell (the Garage image has no /bin/sh)")

garage_tls_cfg = read("garage-tls/Caddyfile")
if "tls1.3" not in garage_tls_cfg or "reverse_proxy http://garage:3900" not in garage_tls_cfg:
    fail("garage-tls must terminate TLS 1.3 and proxy to http://garage:3900")
for name in ("bank", "classroom", "submission", "judge-broker", "generator"):
    env = services[name].get("environment") or {}
    if env.get("CMS_S3_ENDPOINT") != "https://garage-tls:3900":
        fail(f"{name} does not point at TLS Garage proxy (https://garage-tls:3900)")
    if not env.get("CMS_S3_CA_FILE"):
        fail(f"{name} does not set CMS_S3_CA_FILE for S3 TLS verification")
    if "AWS_ACCESS_KEY_ID" in env or "AWS_SECRET_ACCESS_KEY" in env:
        fail(f"{name} must load S3 credentials from secret files, not compose environment")

expected_s3_keys = {
    "backup": "walg_writer_s3_access_key_id",
    "bank": "bank_rw_s3_access_key_id",
    "classroom": "bank_rw_s3_access_key_id",
    "submission": "submission_rw_s3_access_key_id",
    "judge-broker": "judge_ro_s3_access_key_id",
    "generator": "generator_rw_s3_access_key_id",
}
for name, expected_secret in expected_s3_keys.items():
    if expected_secret not in secret_sources(name):
        fail(f"{name} does not mount its scoped Garage S3 key ({expected_secret})")

valkey_conf = read("valkey/valkey.conf")
if "maxmemory-policy allkeys-lfu" not in valkey_conf:
    fail("valkey does not enforce maxmemory-policy allkeys-lfu")
if "aclfile /run/secrets/valkey_acl" not in valkey_conf:
    fail("valkey does not load credentials from the mounted aclfile")
if not re.search(r"^port\s+0\s*$", valkey_conf, re.M) or not re.search(r"^tls-port\s+6379\s*$", valkey_conf, re.M):
    fail("valkey must disable cleartext (port 0) and enable tls-port 6379")
if "tls-auth-clients yes" not in valkey_conf:
    fail("valkey must require client TLS certificates (tls-auth-clients yes)")
if "--requirepass" in " ".join(str(part) for part in (services["valkey"].get("command") or [])):
    fail("valkey passes its password in argv")
valkey_internal = re.search(r"^maxmemory\s+(\d+)mb\s*$", valkey_conf, re.M)
if not valkey_internal or int(valkey_internal.group(1)) * 1024 * 1024 >= memory_bytes("valkey"):
    fail("valkey internal maxmemory is not below its container memory limit")

nats_conf = read("nats/nats.conf")
if "jetstream {" not in nats_conf or "store_dir" not in nats_conf:
    fail("nats is not configured for JetStream")
if "tls {" not in nats_conf or "verify: true" not in nats_conf:
    fail("nats must enable native TLS with verify: true")
if 'include "../../run/secrets/nats_auth_conf"' not in nats_conf:
    fail("nats does not load credentials from the mounted secret include")
if "--pass" in " ".join(str(part) for part in (services["nats"].get("command") or [])):
    fail("nats passes its password in argv")
nats_internal = re.search(r"max_memory_store:\s*(\d+)MB", nats_conf)
if not nats_internal or int(nats_internal.group(1)) * 1024 * 1024 >= memory_bytes("nats"):
    fail("nats max_memory_store is not below its container memory limit")
streams = json.loads(read("nats/streams.json"))
stream_bytes = sum(int(stream.get("max_bytes", 0)) for stream in streams.get("streams", []))
file_store = re.search(r"max_file_store:\s*(\d+)GB", nats_conf)
if not file_store or stream_bytes > int(file_store.group(1)) * 1024 * 1024 * 1024:
    fail("nats max_file_store is smaller than the declared stream max_bytes total")
for name in ("gateway", "auth", "control", "bank", "classroom", "submission", "judge-broker", "generator"):
    env = services[name].get("environment") or {}
    if env.get("CMS_NATS_URL") != "tls://nats:4222":
        fail(f"{name} does not use tls://nats:4222")
    if env.get("CMS_VALKEY_URL") != "rediss://valkey:6379":
        fail(f"{name} does not use rediss://valkey:6379")

stack_init = services["stack-init"]
if stack_init.get("restart") not in ("no", False):
    fail("stack-init must be a one-shot container (restart: no)")
stack_init_sh = read("stack-init/init.sh")
for needle in ("wal-g", "submissions", "walg-writer", "bank-rw", "submission-rw", "judge-ro", "generator-rw", "nats_bootstrap.py"):
    if needle not in stack_init_sh:
        fail(f"stack-init/init.sh is missing {needle} provisioning")

database_dockerfile = read("postgres/Dockerfile")
if not re.search(r"FROM\s+postgres:18\.[0-9]+@sha256:[0-9a-f]{64}", database_dockerfile):
    fail("database build is not pinned to PostgreSQL 18 by digest")
postgres_conf = read("postgres/postgresql.conf")
if not re.search(r"^ssl\s*=\s*on\s*$", postgres_conf, re.M):
    fail("PostgreSQL ssl is not on")
if "TLSv1.3" not in postgres_conf:
    fail("PostgreSQL does not require TLSv1.3")
pg_hba = code_only(read("postgres/pg_hba.conf"))
if (
    not re.search(r"^hostssl\s+all\s+all\s+0\.0\.0\.0/0\s+scram-sha-256\s*$", pg_hba, re.M)
    or not re.search(r"^hostssl\s+all\s+all\s+::/0\s+scram-sha-256\s*$", pg_hba, re.M)
    or not re.search(r"^hostnossl\s+all\s+all\s+0\.0\.0\.0/0\s+reject\s*$", pg_hba, re.M)
    or not re.search(r"^hostnossl\s+all\s+all\s+::/0\s+reject\s*$", pg_hba, re.M)
):
    fail("pg_hba.conf must require hostssl and reject hostnossl")
if not re.search(r"^archive_mode\s*=\s*on\s*$", postgres_conf, re.M):
    fail("PostgreSQL archive_mode is not on")
match = re.search(r"^archive_timeout\s*=\s*(\d+)\s*$", postgres_conf, re.M)
if not match:
    fail("PostgreSQL archive_timeout is not set")
archive_timeout = int(match.group(1))
if archive_timeout > 300:
    fail(f"archive_timeout is {archive_timeout}s; RPO <= 5 min requires <=300s")
if "wal-g wal-push" not in postgres_conf:
    fail("PostgreSQL archive_command does not ship WAL through WAL-G (wal-g wal-push)")

for name in ("auth", "control", "bank", "classroom", "submission", "generator"):
    env = services[name].get("environment") or {}
    url = str(env.get("DATABASE_URL", ""))
    if "sslmode=verify-full" not in url:
        fail(f"{name} DATABASE_URL must enforce sslmode=verify-full")
    if env.get("PGPASSFILE") != "/run/cmslearn/db.pgpass":
        fail(f"{name} does not set PGPASSFILE=/run/cmslearn/db.pgpass")
    secrets_targets = {item.get("target") for item in (services[name].get("secrets") or []) if isinstance(item, dict)}
    if "db_password" not in secrets_targets:
        fail(f"{name} does not mount its db_password secret")
note("native data-plane TLS, per-bucket Garage keys, and idempotent stack-init verified")

# ── observability profiles, per-profile collectors, retention ───────────────────────────────────
manifest = json.loads(read("observability.json"))
allowed = set(manifest.get("allowed_profiles", []))
if allowed != {"obs-lean", "obs-apm"}:
    fail("observability.json allowed_profiles must be obs-lean and obs-apm")
shared = list(manifest.get("shared_services", []))
for profile, spec in manifest.get("profiles", {}).items():
    if profile not in allowed:
        fail(f"observability.json declares an unknown profile: {profile}")
    for name in spec.get("services", []):
        svc = services.get(name)
        if not svc:
            fail(f"{profile} service {name} is missing from compose")
        profiles = svc.get("profiles") or []
        if profile not in profiles:
            fail(f"{name} is not assigned to the {profile} profile")
        if "obs-lean" in profiles and "obs-apm" in profiles:
            fail(f"{name} is assigned to both observability profiles")
    total = sum(memory_bytes(name) for name in list(spec.get("services", [])) + shared)
    budget = int(spec.get("memory_budget_bytes", 0))
    if total > budget:
        fail(f"{profile} memory limit total {total} bytes exceeds the {spec.get('memory_budget_label')} budget ({budget} bytes)")

lean = manifest["profiles"]["obs-lean"]
apm = manifest["profiles"]["obs-apm"]


def flag_value(service_name, flag_prefix):
    command = services[service_name].get("command") or []
    if isinstance(command, str):
        command = command.split()
    for item in command:
        if str(item).startswith(flag_prefix):
            return str(item)[len(flag_prefix):]
    return None


for name, kind, days in [
    ("victoriametrics", "metrics", lean["metrics_retention_days"]),
    ("victorialogs", "logs", lean["logs_retention_days"]),
    ("victoriatraces", "traces", lean["traces_retention_days"]),
]:
    actual = flag_value(name, "-retentionPeriod=")
    if actual != f"{days}d":
        fail(f"obs-lean {kind} retention is {actual}, expected {days}d")

lean_otel = read("otel/collector-lean.yaml")
for signal, exporter, endpoint, service in [
    ("metrics", "otlphttp/victoriametrics", "http://victoriametrics:8428/opentelemetry/v1/metrics", "victoriametrics"),
    ("logs", "otlphttp/victorialogs", "http://victorialogs:9428/insert/opentelemetry/v1/logs", "victorialogs"),
    ("traces", "otlphttp/victoriatraces", "http://victoriatraces:10428/insert/opentelemetry/v1/traces", "victoriatraces"),
]:
    if endpoint not in lean_otel or not pipeline_routes(lean_otel, signal, exporter):
        fail(f"obs-lean {signal} pipeline is not routed to {service}")

apm_otel = read("otel/collector-apm.yaml")
if "endpoint: signoz-otel-collector:4317" not in apm_otel:
    fail("obs-apm collector does not route to signoz-otel-collector:4317")
for signal in ("metrics", "logs", "traces"):
    if not pipeline_routes(apm_otel, signal, "otlp/signoz"):
        fail(f"obs-apm {signal} pipeline is not routed to signoz-otel-collector")

signoz_otel = read("obs-apm/signoz-otel-collector.yaml")
for signal, exporter, table in [
    ("traces", "clickhousetraces", "signoz_traces"),
    ("metrics", "signozclickhousemetrics", "signoz_metrics"),
    ("logs", "clickhouselogsexporter", "signoz_logs"),
]:
    if table not in signoz_otel or "clickhouse:9000" not in signoz_otel or not pipeline_routes(signoz_otel, signal, exporter):
        fail(f"obs-apm collector does not export {signal} to ClickHouse ({exporter})")
if "${env:CLICKHOUSE_PASSWORD}" not in signoz_otel:
    fail("obs-apm collector is missing ClickHouse credentials")
retention_sql = read("obs-apm/retention.sql")
for table_fragment, days, label in [
    ("signoz_logs.logs_v2", apm["logs_retention_days"], "logs"),
    ("signoz_traces.signoz_index_v3", apm["traces_retention_days"], "traces"),
    ("signoz_traces.distributed_traces_v3", apm["traces_retention_days"], "traces"),
    ("signoz_metrics.samples_v4", apm["metrics_retention_days"], "metrics"),
    ("signoz_metrics.time_series_v4", apm["metrics_retention_days"], "metrics"),
]:
    match = re.search(rf"ALTER TABLE IF EXISTS {re.escape(table_fragment)}.*?INTERVAL (\d+) DAY", retention_sql, re.S)
    if not match or match.group(1) != str(days):
        fail(f"obs-apm retention.sql does not enforce {days}d {label} ({table_fragment})")
retention_apply = read("obs-apm/apply-retention.sh")
if "system.tables" not in retention_apply or "SHOW CREATE TABLE" not in retention_apply or "TTL" not in retention_apply or "is missing" not in retention_apply:
    fail("signoz-retention does not verify system.tables TTL after applying retention.sql")
note("obs-lean (base) and obs-apm (overlay) profiles, budgets, routing, and retention verified")

# ── ADR 0090: local WAL spool, continuous offsite WAL mirror, restic cadence, split keys, mTLS ──
contract = json.loads(read("backup/contract.json"))
pg = contract.get("postgres", {})
if int(pg.get("archive_timeout_seconds", 0)) != archive_timeout:
    fail("backup/contract.json archive_timeout_seconds disagrees with postgresql.conf")
if int(pg.get("rpo_seconds", 999999)) > 300 or int(pg.get("rto_seconds", 999999)) > 1800:
    fail("backup contract exceeds RPO 300s / RTO 1800s")
if int(pg.get("wal_mirror_interval_seconds", 0)) < 60 or int(pg.get("wal_mirror_interval_seconds", 0)) > 300:
    fail("backup contract wal_mirror_interval_seconds must be in 60..300")
if int(contract.get("garage", {}).get("restic_interval_seconds", 0)) < 900 or int(contract.get("garage", {}).get("restic_interval_seconds", 0)) > 1800:
    fail("backup contract restic_interval_seconds must be in 900..1800")

db_env = services["database"].get("environment") or {}
if not str(db_env.get("WALG_FILE_PREFIX", "")).startswith("/var/lib/wal-spool"):
    fail("database must archive WAL-G to local wal-spool volume")
for bad in ("AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY", "WALG_S3_PREFIX"):
    if bad in db_env:
        fail(f"database must not hold {bad} (use local wal-spool)")
db_mounts = {v.get("target"): v for v in (services["database"].get("volumes") or []) if isinstance(v, dict)}
if "/var/lib/wal-spool" not in db_mounts or db_mounts["/var/lib/wal-spool"].get("read_only"):
    fail("database must mount wal-spool read-write")
bkp_mounts = {v.get("target"): v for v in (services["backup"].get("volumes") or []) if isinstance(v, dict)}
if "/var/lib/wal-spool" not in bkp_mounts or not bkp_mounts["/var/lib/wal-spool"].get("read_only"):
    fail("backup must mount wal-spool read-only")
bkp_env = services["backup"].get("environment") or {}
if not str(bkp_env.get("WALG_OFFSITE_S3_PREFIX", "")).strip():
    fail("backup must set WALG_OFFSITE_S3_PREFIX")
wal_mirror_sh = read("backup/wal-mirror.sh")
if (
    not re.search(r'case "\$WALG_OFFSITE_S3_PREFIX" in\s+\*garage:3900\*\|\*garage-tls:3900\*\)', wal_mirror_sh)
    or not re.search(r'case "\$OFFSITE_S3_ENDPOINT" in\s+\*garage:3900\*\|\*garage-tls:3900\*\)', wal_mirror_sh)
    or "s3 sync" not in wal_mirror_sh
):
    fail("wal-mirror.sh must sync offsite and refuse local Garage endpoints")

for name in ("database", "backup"):
    env = services[name].get("environment") or {}
    for key, value in env.items():
        if key in ("WALG_PGP_KEY", "WALG_PGP_PRIVATE_KEY") or "private" in str(value).lower():
            fail(f"production host carries a WAL-G private key (env {key})")
    if "public" not in str(env.get("WALG_PGP_KEY_PATH", "")):
        fail(f"{name} WALG_PGP_KEY_PATH must reference the public key only")

run_sh = read("backup/run.sh")
restic_line = next((i for i, line in enumerate(run_sh.splitlines()) if "restic-garage.sh" in line and not line.lstrip().startswith("#")), None)
walg_line = next((i for i, line in enumerate(run_sh.splitlines()) if "wal-g-basebackup.sh" in line and not line.lstrip().startswith("#")), None)
if restic_line is None or walg_line is None or restic_line > walg_line:
    fail("Garage snapshot must complete before the PostgreSQL base backup")
if "run_wal_mirror_loop" not in run_sh or "run_garage_restic_loop" not in run_sh:
    fail("backup/run.sh must run continuous WAL mirror and periodic Garage restic loops")
if "flock -n" not in run_sh or ') 9>"$LOCK_FILE"' not in run_sh:
    fail("backup must use subshell flock -n single-flight locking")

restic_script = read("backup/restic-garage.sh")
if "meta snapshot" not in restic_script or "env -u AWS_ENDPOINT" not in restic_script:
    fail("restic-garage.sh must take a consistent meta snapshot using offsite-only credentials")
if re.search(r"restic\s+(forget|prune|delete)", restic_script):
    fail("production restic backup runs forget/prune on the backup host")
drill = code_only(read("backup/restore-drill.sh"))
for needle in ("RESTORE_DRILL_ISOLATED_HOST", "RESTORE_DRILL_UNLOCKED", "RESTORE_DRILL_OFFLINE_KEY_FILE", "garage-tls:3900", "audit.audit_log", "source_sha256", "wal-g backup-fetch"):
    if needle not in drill:
        fail(f"restore-drill.sh is missing {needle}")

# Split seal keys + generator_seal_key + loopback 8444 mTLS cmsctl
if "auth_seal_master_key" not in secret_sources("auth") or "control_seal_master_key" in secret_sources("auth"):
    fail("auth must mount auth_seal_master_key only")
if "control_seal_master_key" not in secret_sources("control") or "auth_seal_master_key" in secret_sources("control"):
    fail("control must mount control_seal_master_key only")
if "seal_master_key" in (config.get("secrets") or {}):
    fail("shared seal_master_key secret must be split into auth_seal_master_key and control_seal_master_key")
if "generator_seal_key" not in secret_sources("generator"):
    fail("generator must mount generator_seal_key as a secret file")
gen_env = services["generator"].get("environment") or {}
if "CMSLEARN_SEAL_KEY" in gen_env or "GENERATOR_SEAL_KEY" in gen_env:
    fail("generator must not receive plaintext seal key via environment variable")
if gen_env.get("CMS_GENERATOR_SEAL_KEY_FILE") != "/run/secrets/generator_seal_key":
    fail("generator must set CMS_GENERATOR_SEAL_KEY_FILE=/run/secrets/generator_seal_key")
if "CMSLEARN_NSJAIL_PATH" in gen_env:
    fail("generator must not run local nsjail (ADR 0086)")
control_env = services["control"].get("environment") or {}
if "CMS_ADMIN_SOCKET" in control_env:
    fail("control must replace container-trapped CMS_ADMIN_SOCKET with loopback mTLS 8444")
if control_env.get("CMS_ADMIN_MTLS_LISTEN_ADDR") != "0.0.0.0:8444":
    fail("control must set CMS_ADMIN_MTLS_LISTEN_ADDR=0.0.0.0:8444")
control_ports = [
    (p.get("host_ip"), str(p.get("published")), str(p.get("target")))
    for p in (services["control"].get("ports") or [])
    if isinstance(p, dict)
]
if ("127.0.0.1", "8444", "8444") not in control_ports:
    fail("control must bind operator mTLS port strictly to 127.0.0.1:8444:8444")
if "secrets/" not in read(".gitignore"):
    fail("deploy/.gitignore does not exclude secrets/")
note("local WAL spool, continuous mirror, restic cadence, split seal keys, and loopback 8444 mTLS verified")
PY

# ── 4. restore-drill preflight ──────────────────────────────────────────────────────────────────
preflight() {
  local env_args=("$@")
  set +e
  out="$(env -u RESTORE_DRILL_ISOLATED_HOST -u RESTORE_DRILL_UNLOCKED \
      -u RESTORE_DRILL_OFFLINE_KEY_FILE -u RESTIC_PASSWORD_FILE -u DEPLOYMENT_ENV "${env_args[@]}" \
      bash "$deploy/backup/restore-drill.sh" --preflight 2>&1)"
  rc=$?
  set -e
}
key_file="$work/offline-private.key"
printf -- '-----BEGIN PGP PRIVATE KEY BLOCK-----\ngate-only-key\n-----END PGP PRIVATE KEY BLOCK-----\n' > "$key_file"
restic_password="$work/restic.password"
printf 'gate-restic-password\n' > "$restic_password"
garage_rpc="$work/garage.rpc"
printf 'gate-rpc-secret\n' > "$garage_rpc"
garage_admin="$work/garage.admin"
printf 'gate-admin-token\n' > "$garage_admin"
mkdir -p "$work/bin"
for tool in wal-g restic psql pg_ctl aws garage curl; do
  printf '#!/bin/sh\nexit 0\n' > "$work/bin/${tool}"
  chmod +x "$work/bin/${tool}"
done

preflight
[ "$rc" -ne 0 ] || fail "restore drill accepted a run without the isolated verifier host gate"
grep -q 'isolated verifier host' <<<"$out" || fail "restore drill refusal does not name the isolated verifier host"

preflight RESTORE_DRILL_ISOLATED_HOST=1
[ "$rc" -ne 0 ] || fail "restore drill accepted a run without the operator-unlocked offline key"
grep -q 'operator-unlocked offline key' <<<"$out" || fail "restore drill refusal does not name the operator-unlocked offline key"

preflight RESTORE_DRILL_ISOLATED_HOST=1 RESTORE_DRILL_UNLOCKED=1 \
  RESTORE_DRILL_OFFLINE_KEY_FILE="$key_file" RESTIC_PASSWORD_FILE="$restic_password" \
  WALG_S3_PREFIX="s3://garage-tls:3900/wal-g" RESTORE_DRILL_TARGET_TIME="latest" \
  GARAGE_RPC_SECRET_FILE="$garage_rpc" GARAGE_ADMIN_TOKEN_FILE="$garage_admin" \
  PGDATA="$work/restore-drill/pgdata" RESTORE_DRILL_SCRATCH_ROOT="$work/restore-drill" \
  DEPLOYMENT_ENV=staging PATH="$work/bin:$PATH"
[ "$rc" -ne 0 ] || fail "restore drill accepted a local Garage WALG_S3_PREFIX"
grep -q 'offsite WAL mirror' <<<"$out" || fail "restore drill refusal does not name offsite WAL mirror"

preflight RESTORE_DRILL_ISOLATED_HOST=1 RESTORE_DRILL_UNLOCKED=1 \
  RESTORE_DRILL_OFFLINE_KEY_FILE="$key_file" RESTIC_PASSWORD_FILE="$restic_password" \
  WALG_S3_PREFIX="s3://offsite.example.com/gate/wal-g" RESTORE_DRILL_TARGET_TIME="latest" \
  GARAGE_RPC_SECRET_FILE="$garage_rpc" GARAGE_ADMIN_TOKEN_FILE="$garage_admin" \
  PGDATA="$work/restore-drill/pgdata" RESTORE_DRILL_SCRATCH_ROOT="$work/restore-drill" \
  DEPLOYMENT_ENV=staging PATH="$work/bin:$PATH"
[ "$rc" -eq 0 ] || fail "restore drill preflight failed with the gates satisfied: $out"
note "restore drill refuses missing gates and local Garage WAL prefix"

# ── 5. offline restic prune refuses production ──────────────────────────────────────────────────
set +e
prune_out="$(env -u OFFLINE_MAINTENANCE -u RESTORE_DRILL_ISOLATED_HOST -u RESTIC_ADMIN_REPOSITORY \
  DEPLOYMENT_ENV=production bash "$deploy/backup/restic-prune.sh" 2>&1)"
prune_rc=$?
set -e
[ "$prune_rc" -ne 0 ] || fail "offline restic prune accepted a production run"
grep -q 'restic-prune refused' <<<"$prune_out" || fail "offline restic prune refusal does not name restic-prune"
note "offline restic prune refuses production"

# ── 6. backup health marker checks ──────────────────────────────────────────────────────────────
bash -c 'exec -a /usr/local/bin/run.sh sleep 60' &
stub_pid=$!
cleanup_work() { kill "$stub_pid" 2>/dev/null || true; rm -rf "$work"; }
trap cleanup_work EXIT
health_dir="$work/health"
mkdir -p "$health_dir"
run_health() {
  set +e
  health_out="$(env -u BACKUP_MAX_AGE_HOURS BACKUP_DIR="$health_dir" bash "$deploy/backup/health.sh" 2>&1)"
  health_rc=$?
  set -e
}
run_health
[ "$health_rc" -eq 0 ] || fail "backup health rejected a fresh install"
printf 'old\n' > "$health_dir/last-success"
touch -d '40 hours ago' "$health_dir/last-success"
run_health
[ "$health_rc" -ne 0 ] || fail "backup health accepted a stale success marker"
touch -d '1 minute ago' "$health_dir/last-success"
printf 'new-failure\n' > "$health_dir/last-failure"
run_health
[ "$health_rc" -ne 0 ] || fail "backup health accepted a newer failure marker"
rm -f "$health_dir/last-failure"
run_health
[ "$health_rc" -eq 0 ] || fail "backup health rejected a fresh success marker: $health_out"
note "backup health fails on stale or failed backups and recovers on a fresh marker"

# ── 7. backup failure path marks health red ─────────────────────────────────────────────────────
fail_dir="$work/backup-fail"
mkdir -p "$fail_dir"
set +e
BACKUP_ONCE=1 BACKUP_DIR="$fail_dir" DATABASE_URL="postgres://gate@database/gate" \
  WALG_PGP_KEY_PATH="/run/secrets/walg_pg_public_key" \
  RESTIC_REPOSITORY="s3:https://offsite.example.com/cms-learn-garage" \
  RESTIC_PASSWORD_FILE="$work/missing-restic-password" \
  bash "$deploy/backup/run.sh" >"$work/runfail.out" 2>&1
runfail_rc=$?
set -e
[ "$runfail_rc" -ne 0 ] || fail "backup failure path reported success"
[ -f "$fail_dir/last-failure" ] && [ ! -f "$fail_dir/last-success" ] \
  || fail "backup failure path left the health marker green"
note "backup failure path exits non-zero and marks health failed"

# ── 8. rootless certificate issuance smoke test (host stub, atomic symlink swap) ────────────────
cat > "$work/bin/step" <<'STUB'
#!/bin/sh
if [ "$1" = "ca" ] && [ "$2" = "health" ]; then exit 0; fi
if [ "$1" = "ca" ] && [ "$2" = "certificate" ]; then
  printf '%s\n' "$*" >> "$STEP_LOG"
  printf 'CERT %s\n' "$3" > "$4"
  printf 'KEY %s\n' "$3" > "$5"
  exit 0
fi
exit 0
STUB
chmod +x "$work/bin/step"
: > "$work/step.log"
cp "$key_file" "$work/root_ca.crt"
printf 'gate-provisioner-password\n' > "$work/prov.password"
PATH="$work/bin:$PATH" STEP_LOG="$work/step.log" ISSUE_ONCE=1 \
  CERT_ROOT="$work/certs" STEP_CA_ROOT="$work/root_ca.crt" \
  PROVISIONER_PASSWORD_FILE="$work/prov.password" \
  sh "$deploy/step-ca/issue-certs.sh" >"$work/issue.out" 2>&1 \
  || fail "certificate issuance smoke failed: $(tail -3 "$work/issue.out" 2>/dev/null | tr '\n' ' ')"
for svc in gateway auth control bank classroom submission judge generator database nats valkey garage-tls backup stack-init; do
  [ -L "$work/certs/$svc/current" ] || fail "certificate issuance did not use an atomic symlink for ${svc}"
  [ -s "$work/certs/$svc/current/tls.crt" ] && [ -s "$work/certs/$svc/current/tls.key" ] && [ -s "$work/certs/$svc/current/ca.crt" ] \
    || fail "certificate issuance did not produce leaf files for ${svc}"
done
for svc in gateway auth control bank classroom submission judge generator; do
  grep -q "cms-${svc} .*--not-after 24h" "$work/step.log" \
    || fail "certificate issuance did not request a 24h leaf for cms-${svc}"
done
note "rootless certificate issuance smoke produced 8 app + 6 infra identities via atomic symlinks"

# ── 9. bootstrap SQL contract (stdin \set + \i roles.sql, migrate:up only) ──────────────────────
roles_dir="$work/roles"
mkdir -p "$roles_dir"
for role in auth_migrator auth_app control_migrator control_app control_audit_writer bank_migrator bank_app classroom_migrator classroom_app submission_migrator submission_app generator_migrator generator_app; do
  printf 'gate-%s-secret\n' "$role" > "$roles_dir/${role}.password"
done
mig_root="$work/migrations"
for svc in auth control bank classroom submission generator; do
  mkdir -p "$mig_root/$svc/migrations"
  printf -- '-- migrate:up\nCREATE TABLE keep_me_%s ();\n-- migrate:down\nDROP TABLE keep_me_%s;\n' "$svc" "$svc" > "$mig_root/$svc/migrations/0001_init.sql"
done
cat > "$work/bin/psql" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$PSQL_ARGS_LOG"
case "$*" in
  *to_regrole*) echo f; exit 0 ;;
  *"SELECT 1 FROM public.schema_migrations"*) : ;;
esac
case "$*" in
  *"-f -"*) cat >> "$PSQL_STDIN_LOG"; printf '\n---CALL---\n' >> "$PSQL_STDIN_LOG" ;;
esac
exit 0
STUB
chmod +x "$work/bin/psql"
export PSQL_ARGS_LOG="$work/psql-args.log"
export PSQL_STDIN_LOG="$work/psql-stdin.log"
: > "$PSQL_ARGS_LOG"; : > "$PSQL_STDIN_LOG"
PATH="$work/bin:$PATH" PGHOST=gate PGPORT=5432 PGUSER=postgres PGPASSFILE=/dev/null \
  ROLES_SQL="$deploy/postgres/roles.sql" MIGRATIONS_ROOT="$mig_root" ROLE_PASSWORD_DIR="$roles_dir" \
  bash "$deploy/postgres/bootstrap.sh" >"$work/bootstrap.out" 2>&1 \
  || fail "bootstrap script failed against stub psql"
grep -Fq "\\set auth_migrator_password 'gate-auth_migrator-secret'" "$PSQL_STDIN_LOG" \
  || fail "bootstrap does not pass role passwords via stdin \\set"
if grep -q 'gate-auth_migrator-secret' "$PSQL_ARGS_LOG"; then
  fail "bootstrap leaks a role password in psql argv"
fi
if grep -q 'DROP TABLE keep_me_' "$PSQL_STDIN_LOG"; then
  fail "bootstrap applies the migrate:down section"
fi
note "bootstrap applies roles.sql via stdin and only migrate:up with a ledger"

# ── 10. Garage S3 manifest hash comparison (positive + negative) ────────────────────────────────
cat > "$work/bin/aws" <<'STUB'
#!/bin/sh
uri=""
for arg in "$@"; do
  case "$arg" in s3://*) uri="$arg" ;; esac
done
case "$uri" in
  */good) printf 'known-good-content' ;;
  */bad) printf 'tampered-content' ;;
  *) exit 1 ;;
esac
STUB
chmod +x "$work/bin/aws"
good_hash="$(printf 'known-good-content' | sha256sum | awk '{print $1}')"
printf 'cms-learn good %s\n' "$good_hash" > "$work/manifest-good.txt"
printf 'cms-learn good %064d\n' 0 > "$work/manifest-bad.txt"
set +e
PATH="$work/bin:$PATH" bash "$deploy/backup/restore-drill.sh" --check-manifest "$work/manifest-good.txt" >"$work/manifest-good.out" 2>&1
good_rc=$?
PATH="$work/bin:$PATH" bash "$deploy/backup/restore-drill.sh" --check-manifest "$work/manifest-bad.txt" >"$work/manifest-bad.out" 2>&1
bad_rc=$?
set -e
[ "$good_rc" -eq 0 ] || fail "Garage manifest hash check rejected a matching object: $(cat "$work/manifest-good.out")"
[ "$bad_rc" -ne 0 ] || fail "Garage manifest hash check accepted a tampered object"
grep -q 'sha256' "$work/manifest-bad.out" || fail "Garage manifest failure does not name the mismatched sha256"
note "Garage S3 manifest hash check accepts a match and rejects a tampered object"

# ── 11. retention post-apply verification (positive + wrong TTL + missing table) ────────────────
cat > "$work/bin/clickhouse-client" <<'STUB'
#!/bin/sh
query=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    --query) query="$2"; shift 2 ;;
    --queries-file) shift 2 ;;
    --multiquery) shift ;;
    *) shift ;;
  esac
done
case "$query" in
  "SELECT count() FROM system.tables"*)
    if [ "${STUB_MISSING:-0}" = "1" ] && echo "$query" | grep -q "signoz_logs"; then echo 0; else echo 1; fi ;;
  "SHOW CREATE TABLE"*)
    if [ "${STUB_BAD_TTL:-0}" = "1" ]; then
      echo "CREATE TABLE x (ts DateTime) ENGINE = MergeTree ORDER BY ts"
    else
      case "$query" in
        *logs_v2*|*signoz_index_v3*|*distributed_traces_v3*) echo "CREATE TABLE x (ts DateTime) ENGINE = MergeTree ORDER BY ts TTL toDateTime(ts) + INTERVAL 14 DAY" ;;
        *) echo "CREATE TABLE x (ts DateTime) ENGINE = MergeTree ORDER BY ts TTL toDateTime(ts) + INTERVAL 30 DAY" ;;
      esac
    fi ;;
  *) echo 0 ;;
esac
STUB
chmod +x "$work/bin/clickhouse-client"
printf 'gate-clickhouse-password\n' > "$work/clickhouse.password"
run_retention() {
  local extra="$1"
  set +e
  env -u STUB_MISSING -u STUB_BAD_TTL $extra CLICKHOUSE_CLIENT="$work/bin/clickhouse-client" \
    CLICKHOUSE_PASSWORD_FILE="$work/clickhouse.password" RETENTION_SQL="$deploy/obs-apm/retention.sql" \
    bash "$deploy/obs-apm/apply-retention.sh" >"$work/retention.out" 2>&1
  retention_rc=$?
  set -e
}
run_retention ""
[ "$retention_rc" -eq 0 ] || fail "retention verification rejected a valid TTL set: $(tail -2 "$work/retention.out" | tr '\n' ' ')"
run_retention "STUB_BAD_TTL=1"
[ "$retention_rc" -ne 0 ] || fail "retention verification accepted a missing TTL"
grep -q 'does not have the' "$work/retention.out" || fail "retention TTL failure does not name the wrong TTL"
run_retention "STUB_MISSING=1"
[ "$retention_rc" -ne 0 ] || fail "retention verification accepted a missing table"
grep -q 'is missing from system.tables' "$work/retention.out" || fail "retention failure does not name the missing table"
note "retention verification accepts valid TTLs and rejects wrong TTL or missing table"

printf 'deploy gate: OK\n'
