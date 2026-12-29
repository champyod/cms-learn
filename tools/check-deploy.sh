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

note "obs-apm services stay out of the base compose"
for name in otel-collector-apm signoz clickhouse signoz-otel-collector signoz-retention \
  signoz-schema-migrator; do
  if grep -Eq "^  ${name}:[[:space:]]*$" "$deploy/docker-compose.yml"; then
    fail "obs-apm service ${name} must live in deploy/docker-compose.apm.yml, not docker-compose.yml"
  fi
done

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
import ipaddress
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


def tmpfs_options(svc):
    entries = svc.get("tmpfs") or []
    if isinstance(entries, str):
        entries = [entries]
    out = {}
    for entry in entries:
        if isinstance(entry, dict):
            target = str(entry.get("target", ""))
            out[target] = ["mode=" + str(entry["mode"])] if entry.get("mode") else []
            continue
        text = str(entry)
        target, _, rest = text.partition(":")
        out[target] = [part for part in rest.split(",") if part]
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
    "obs-apm/clickhouse-cluster.xml",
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
    "proxy", "crowdsec", "crowdsec-init", "step-ca", "step-ca-issuer", "garage", "garage-tls", "valkey", "nats",
    "stack-init-garage", "stack-init-nats", "database", "db-bootstrap", "obs-guard", "pki-init", "backup", "llm-egress-proxy",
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
    "pki-init": {"CHOWN", "DAC_OVERRIDE", "FOWNER"},
    "clickhouse": {"CHOWN", "SETGID", "SETUID"},
    "step-ca": {"NET_BIND_SERVICE"},
    "database": {"CHOWN", "DAC_OVERRIDE", "FOWNER", "SETUID", "SETGID"},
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
    run_options = tmpfs_options(svc).get("/run/cmslearn")
    if run_options is not None:
        if name == "control":
            if not {"uid=10001", "gid=10001", "mode=0750"}.issubset(set(run_options)):
                fail("control tmpfs /run/cmslearn is not owned by 10001:10001 with mode 0750")
        elif name == "database":
            if "mode=0755" not in run_options:
                fail("database tmpfs /run/cmslearn is not mode 0755 for the root-owned TLS copy")
        else:
            mode = next((part.split("=", 1)[1] for part in run_options if part.startswith("mode=")), "")
            if mode not in ("1777", "0o1777"):
                fail(f"{name} tmpfs /run/cmslearn is not writable by the non-root service user")

for name, message in [
    ("proxy", "proxy has no /tmp tmpfs for the internal CA truststore install"),
    ("db-bootstrap", "db-bootstrap has no /tmp tmpfs for mktemp under read_only"),
    ("crowdsec", "crowdsec has no /tmp tmpfs"),
    ("backup", "backup has no /tmp tmpfs for restic temp packs"),
]:
    if "/tmp" not in tmpfs_options(services[name]):
        fail(message)
if "/uploads" not in tmpfs_options(services["gateway"]):
    fail("gateway has no writable /uploads tmpfs for Drogon uploads")
if "/tmp" not in tmpfs_options(services["gateway"]):
    fail("gateway has no writable /tmp tmpfs")

# Postgres memory limit alignment (ADR 0091/0092)
if memory_bytes("database") < 2048 * 1024 * 1024:
    fail(f"database memory limit ({memory_bytes('database')} bytes) must be >= 2048m")

# Preserve AppArmor runtime requirement for nsjail MS_PRIVATE mounts on judge-runner (a18166a).
if not any("apparmor=unconfined" in str(item) for item in (services["judge-runner"].get("security_opt") or [])):
    fail("judge-runner does not set apparmor=unconfined for nsjail MS_PRIVATE mounts")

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
if judge_runner.get("cgroup") != "host":
    fail("judge-runner must set cgroup: host for the read-only cgroup bind mount")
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
subnets = {}
for net_name in ("edge", "app-net", "data-net", "garage-net", "judge-net", "llm-link", "obs-net", "egress"):
    net = networks.get(net_name)
    if not net:
        fail(f"network {net_name} is missing from docker-compose.yml")
    configs = (net.get("ipam") or {}).get("config") or []
    subnet = str(configs[0].get("subnet", "")) if configs else ""
    if not subnet:
        fail(f"network {net_name} does not pin an explicit ipam subnet")
    subnets[net_name] = subnet
if subnets["edge"] != "192.0.2.0/28":
    fail("edge network subnet must be 192.0.2.0/28 for the pinned proxy address")
segments = list(subnets.items())
for index, (net_name, subnet) in enumerate(segments):
    for other_name, other_subnet in segments[index + 1:]:
        if ipaddress.ip_network(subnet, strict=False).overlaps(ipaddress.ip_network(other_subnet, strict=False)):
            fail(f"network {net_name} subnet overlaps {other_name}")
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
if secret_sources("gateway") - {"valkey_password"}:
    fail("gateway must hold only the valkey_password secret")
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

pki_init = services["pki-init"]
if pki_init.get("restart") not in ("no", False):
    fail("pki-init must be a one-shot container (restart: no)")
pki_cmd = " ".join(str(p) for p in ((pki_init.get("command") or []) if isinstance(pki_init.get("command"), list) else [pki_init.get("command") or ""]))
for needle, message in [
    ("chown -R 1000:1000 /pki/step-ca-data /pki/step-ca-root", "pki-init does not give step-ca its volumes (1000:1000)"),
    ("chown -R 10001:10001 /pki/certs/*", "pki-init does not chown the step-ca-cert volumes to 10001:10001"),
    ("chown -R 1001:1001 /pki/garage-data /pki/garage-meta /pki/garage-snapshots", "pki-init does not chown the Garage volumes to 1001:1001"),
    ("mkdir -p /pki/wal-spool/wal-g", "pki-init does not create /pki/wal-spool/wal-g before chown"),
    ("chown -R 999:999 /pki/wal-spool", "pki-init does not chown the wal-spool volume to postgres 999:999"),
]:
    if needle not in pki_cmd:
        fail(message)
pki_sources = {v.get("source") for v in (pki_init.get("volumes") or []) if isinstance(v, dict)}
required_pki_volumes = {
    "step-ca-data", "step-ca-root", "garage-data", "garage-meta", "garage-snapshots", "wal-spool",
    "step-ca-cert-gateway", "step-ca-cert-auth", "step-ca-cert-control", "step-ca-cert-bank",
    "step-ca-cert-classroom", "step-ca-cert-submission", "step-ca-cert-judge",
    "step-ca-cert-generator", "step-ca-cert-database", "step-ca-cert-nats",
    "step-ca-cert-valkey", "step-ca-cert-garage-tls", "step-ca-cert-backup",
    "step-ca-cert-stack-init",
}
missing_pki = sorted(required_pki_volumes - pki_sources)
if missing_pki:
    fail(f"pki-init is missing volumes: {', '.join(missing_pki)}")
for name in ("step-ca", "garage"):
    if ((services[name].get("depends_on") or {}).get("pki-init") or {}).get("condition") != "service_completed_successfully":
        fail(f"{name} does not wait for pki-init")

for name in ("database", "nats", "backup"):
    groups = services[name].get("group_add") or []
    if "10001" not in [str(g) for g in groups]:
        fail(f"{name} does not join group 10001 for the 0640 TLS key")
if str(services["valkey"].get("user", "")) != "10001:10001":
    fail("valkey must run as uid 10001 to read the 0640 TLS key")
db_entry = " ".join(str(p) for p in ((services["database"].get("entrypoint") or []) + (services["database"].get("command") or [])))
if "install -o postgres -g postgres -m 0600 /var/lib/cms-learn/tls/current/tls.key /run/cmslearn/tls/tls.key" not in db_entry:
    fail("database does not copy its TLS key as postgres 0600 into /run/cmslearn/tls")
if "ssl_key_file=/run/cmslearn/tls/tls.key" not in db_entry:
    fail("database does not point ssl_key_file at the postgres-owned copy")
if "exec /usr/local/bin/docker-entrypoint.sh" not in db_entry:
    fail("database entrypoint does not exec the official postgres entrypoint")
if "kill -HUP 1" not in db_entry:
    fail("database TLS copy has no reload loop to survive 12h certificate renewal")
db_health = services["database"].get("healthcheck") or {}
if int(db_health.get("retries", 0)) < 12:
    fail("database healthcheck retries is below 12 for fresh initdb")
if str(db_health.get("start_period", "")) not in ("60s", "1m", "1m0s"):
    fail("database healthcheck start_period is below 60s for fresh initdb")
for image_file, message in [
    ("garage-tls/Dockerfile", "garage-tls image does not run as uid 10001 for the 0640 TLS key"),
    ("stack-init/Dockerfile", "stack-init image does not run as uid 10001 for the 0640 TLS key"),
]:
    if "USER 10001:10001" not in read(image_file):
        fail(message)
note("rootless PKI volumes (pki-init), zero-cap issuer + 10001:10001 TLS readers, and atomic symlink swap verified")

# ── edge: Caddy + direct-edge XFF lock + CrowdSec ───────────────────────────────────────────────
crowdsec_env = services["crowdsec"].get("environment") or {}
collections = str(crowdsec_env.get("COLLECTIONS") or "")
rules = str(crowdsec_env.get("APPSEC_RULES") or "")
if "crowdsecurity/crs" in rules or "crowdsecurity/crs" in collections:
    fail("crowdsec uses the unscoped crowdsecurity/crs rule set")
for collection in ("crowdsecurity/caddy", "crowdsecurity/appsec-virtual-patching"):
    if collection not in collections.split():
        fail(f"crowdsec collections do not install {collection}")
if rules.strip():
    fail("crowdsec APPSEC_RULES must be empty; appsec-virtual-patching is installed as a collection")
if str(crowdsec_env.get("NO_HUB_UPGRADE") or "") != "true":
    fail("crowdsec does not skip hub upgrade over read-only /staging symlinks (NO_HUB_UPGRADE=true)")
appsec_config = read("crowdsec/appsec-config.yaml")
appsec_lines = {line.strip() for line in appsec_config.splitlines()}
if "inband_rules:" not in appsec_lines or "- crowdsecurity/base-config" not in appsec_lines or "- crowdsecurity/vpatch-*" not in appsec_lines:
    fail("crowdsec/appsec-config.yaml does not load crowdsecurity/base-config and crowdsecurity/vpatch-* in-band")
if "crowdsecurity/crs" in appsec_config:
    fail("crowdsec/appsec-config.yaml still references crowdsecurity/crs")
appsec_yaml = read("crowdsec/appsec.yaml")
if "listen_addr: 0.0.0.0:7422" not in appsec_yaml or "appsec_config: cms-learn/inband" not in appsec_yaml:
    fail("crowdsec/appsec.yaml does not wire the inline AppSec listener on 7422")
crowdsec_init = services["crowdsec-init"]
if crowdsec_init.get("restart") not in ("no", False):
    fail("crowdsec-init must be a one-shot container (restart: no)")
crowdsec_init_cmd = " ".join(str(p) for p in ((crowdsec_init.get("entrypoint") or []) + (crowdsec_init.get("command") or [])))
if "cscli bouncers add caddy-bouncer -k" not in crowdsec_init_cmd:
    fail("crowdsec-init does not register the Caddy bouncer")
if not str((crowdsec_init.get("environment") or {}).get("CROWDSEC_API_KEY", "")).strip():
    fail("crowdsec-init does not receive CROWDSEC_API_KEY")
init_sources = {v.get("source") for v in (crowdsec_init.get("volumes") or []) if isinstance(v, dict)}
for source in ("crowdsec-etc", "crowdsec-db"):
    if source not in init_sources:
        fail(f"crowdsec-init does not mount {source}")
init_targets = {v.get("target") for v in (crowdsec_init.get("volumes") or []) if isinstance(v, dict)}
if "/etc/crowdsec/profiles.yaml" not in init_targets:
    fail("crowdsec-init does not mount profiles.yaml for cscli")
if ((services["proxy"].get("depends_on") or {}).get("crowdsec-init") or {}).get("condition") != "service_completed_successfully":
    fail("proxy does not wait for crowdsec-init")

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

stack_garage = services["stack-init-garage"]
stack_nats = services["stack-init-nats"]
for name, svc in (("stack-init-garage", stack_garage), ("stack-init-nats", stack_nats)):
    if svc.get("restart") not in ("no", False):
        fail(f"{name} must be a one-shot container (restart: no)")
if stack_garage.get("network_mode") != "service:garage":
    fail("stack-init-garage must share garage's network namespace for the garage CLI")
garage_meta_mount = {v.get("target"): v for v in (stack_garage.get("volumes") or []) if isinstance(v, dict)}.get("/var/lib/garage/meta")
if not garage_meta_mount or garage_meta_mount.get("read_only") is not True:
    fail("stack-init-garage does not mount garage-meta read-only for the node key")
if str((stack_garage.get("environment") or {}).get("STACK_INIT_PHASE", "")) != "garage":
    fail("stack-init-garage does not select the garage phase")
if str((stack_nats.get("environment") or {}).get("STACK_INIT_PHASE", "")) != "nats":
    fail("stack-init-nats does not select the nats phase")
if "step-ca-cert-stack-init" not in {v.get("source") for v in (stack_nats.get("volumes") or []) if isinstance(v, dict)}:
    fail("stack-init-nats does not mount the stack-init leaf certificate")
for name in ("backup", "auth", "control", "bank", "classroom", "submission", "judge-broker", "generator"):
    deps = services[name].get("depends_on") or {}
    for target in ("stack-init-garage", "stack-init-nats"):
        if (deps.get(target) or {}).get("condition") != "service_completed_successfully":
            fail(f"{name} does not wait for {target}")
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
if not re.search(r"^local\s+all\s+all\s+trust\s*$", pg_hba, re.M):
    fail("pg_hba.conf must trust the container-private local socket for first boot")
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
if "ALTER TABLE IF EXISTS" in retention_sql:
    fail("obs-apm retention.sql uses ALTER TABLE IF EXISTS; ClickHouse does not support IF EXISTS")
for table_fragment, days, label in [
    ("signoz_logs.logs_v2", apm["logs_retention_days"], "logs"),
    ("signoz_traces.signoz_index_v3", apm["traces_retention_days"], "traces"),
    ("signoz_metrics.samples_v4", apm["metrics_retention_days"], "metrics"),
    ("signoz_metrics.time_series_v4", apm["metrics_retention_days"], "metrics"),
]:
    match = re.search(rf"ALTER TABLE {re.escape(table_fragment)}.*?INTERVAL (\d+) DAY", retention_sql, re.S)
    if not match or match.group(1) != str(days):
        fail(f"obs-apm retention.sql does not enforce {days}d {label} ({table_fragment})")
retention_apply = read("obs-apm/apply-retention.sh")
if "system.tables" not in retention_apply or "SHOW CREATE TABLE" not in retention_apply or "TTL" not in retention_apply or "is missing" not in retention_apply:
    fail("signoz-retention does not verify system.tables TTL after applying retention.sql")
for db, table, days in [
    ("signoz_logs", "logs_v2", apm["logs_retention_days"]),
    ("signoz_traces", "signoz_index_v3", apm["traces_retention_days"]),
    ("signoz_metrics", "samples_v4", apm["metrics_retention_days"]),
    ("signoz_metrics", "time_series_v4", apm["metrics_retention_days"]),
]:
    if f"verify_ttl {db} {table} {days}" not in retention_apply:
        fail(f"apply-retention.sh does not verify {db}.{table} TTL {days}d")
if "distributed_traces_v3" in retention_sql or "distributed_traces_v3" in retention_apply:
    fail("obs-apm retention references missing table signoz_traces.distributed_traces_v3")

clickhouse = services["clickhouse"]
clickhouse_mounts = {v.get("target"): v for v in (clickhouse.get("volumes") or []) if isinstance(v, dict)}
cluster_mount = clickhouse_mounts.get("/etc/clickhouse-server/config.d/cluster.xml")
if not cluster_mount or cluster_mount.get("read_only") is not True:
    fail("clickhouse does not mount the cluster/keeper config read-only")
cluster_xml = read("obs-apm/clickhouse-cluster.xml")
for needle, message in [
    ("<remote_servers>", "clickhouse-cluster.xml does not define remote_servers"),
    ("<cluster>", "clickhouse-cluster.xml does not define the cluster"),
    ("<keeper_server>", "clickhouse-cluster.xml does not configure embedded keeper_server"),
    ("<zookeeper>", "clickhouse-cluster.xml does not configure zookeeper"),
    ("<distributed_ddl>", "clickhouse-cluster.xml does not configure distributed_ddl"),
    ("/clickhouse/task_queue/ddl", "clickhouse-cluster.xml does not set the DDL queue path"),
]:
    if needle not in cluster_xml:
        fail(message)
clickhouse_tmpfs = tmpfs_options(clickhouse)
for target in ("/tmp", "/etc/clickhouse-server/users.d", "/var/log/clickhouse-server"):
    if target not in clickhouse_tmpfs:
        fail(f"clickhouse has no tmpfs {target} for read_only")
if int((((clickhouse.get("deploy") or {}).get("resources", {}).get("limits", {}) or {}).get("pids", 0))) < 2048:
    fail("clickhouse pids limit is below 2048 for its background thread pool")
signoz = services["signoz"]
if signoz.get("working_dir") != "/tmp":
    fail("signoz working_dir is not /tmp for queries.active under read_only")
signoz_entry = " ".join(str(p) for p in (signoz.get("entrypoint") or []))
if "/root/signoz" not in signoz_entry:
    fail("signoz entrypoint does not invoke the absolute /root/signoz binary")
if "/tmp" not in tmpfs_options(signoz):
    fail("signoz has no writable /tmp tmpfs for queries.active")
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
take_backup_block = run_sh.split("take_backup()", 1)[1].split("run_wal_mirror_loop()", 1)[0] if "take_backup()" in run_sh and "run_wal_mirror_loop()" in run_sh else ""
if "flock -n" not in take_backup_block or ') 9>"$LOCK_FILE"' not in take_backup_block:
    fail("backup must use subshell flock -n single-flight locking")

restic_script = read("backup/restic-garage.sh")
if "meta snapshot" not in restic_script:
    fail("Garage metadata is copied live without a consistent meta snapshot")
if "env -u AWS_ENDPOINT" not in restic_script:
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
auth_env = services["auth"].get("environment") or {}
if auth_env.get("CMS_AUTH_SEAL_MASTER_KEY") != "/run/secrets/auth_seal_master_key":
    fail("auth does not set CMS_AUTH_SEAL_MASTER_KEY=/run/secrets/auth_seal_master_key")
if "CMS_SEAL_MASTER_KEY_FILE" in auth_env:
    fail("auth must not use CMS_SEAL_MASTER_KEY_FILE")
if auth_env.get("CMS_SEAL_MASTER_KEY_ID") != "seal-mk-1":
    fail("auth does not set CMS_SEAL_MASTER_KEY_ID=seal-mk-1")
if "generator_seal_key" not in secret_sources("generator"):
    fail("generator must mount generator_seal_key as a secret file")
gen_env = services["generator"].get("environment") or {}
if "CMSLEARN_SEAL_KEY" in gen_env or "GENERATOR_SEAL_KEY" in gen_env:
    fail("generator must not receive plaintext seal key via environment variable")
if gen_env.get("CMS_GENERATOR_SEAL_KEY_FILE") != "/run/secrets/generator_seal_key":
    fail("generator must set CMS_GENERATOR_SEAL_KEY_FILE=/run/secrets/generator_seal_key")
if gen_env.get("CMS_GENERATOR_EXECUTION_MODE") != "delegate":
    fail("generator must set CMS_GENERATOR_EXECUTION_MODE=delegate")
if any(key.startswith("CMSLEARN_") for key in gen_env):
    fail("generator env uses legacy CMSLEARN_* keys")
if "CMSLEARN_NSJAIL_PATH" in gen_env:
    fail("generator must not run local nsjail (ADR 0086)")
control_env = services["control"].get("environment") or {}
if "CMS_ADMIN_SOCKET" in control_env:
    fail("control must replace container-trapped CMS_ADMIN_SOCKET with loopback mTLS 8444")
if control_env.get("CMS_ADMIN_MTLS_LISTEN_ADDR") != "0.0.0.0:8444":
    fail("control must set CMS_ADMIN_MTLS_LISTEN_ADDR=0.0.0.0:8444")
if control_env.get("CMS_CONTROL_SEAL_MASTER_KEY") != "/run/secrets/control_seal_master_key":
    fail("control does not set CMS_CONTROL_SEAL_MASTER_KEY=/run/secrets/control_seal_master_key")
if "CMS_SEAL_MASTER_KEY_FILE" in control_env:
    fail("control must not use CMS_SEAL_MASTER_KEY_FILE")
if control_env.get("CMS_SEAL_MASTER_KEY_ID") != "seal-mk-1":
    fail("control does not set CMS_SEAL_MASTER_KEY_ID=seal-mk-1")
for role_key in ("CMS_ADMIN_MTLS_OPS_RO_SANS", "CMS_ADMIN_MTLS_OPS_ADMIN_SANS"):
    san_value = str(control_env.get(role_key, ""))
    san_entries = [part.strip() for part in san_value.split(",")] if san_value else []
    if not san_entries or any(not re.fullmatch(r"cms-ops-[a-z0-9][a-z0-9-]*", entry) for entry in san_entries):
        fail(f"control {role_key} must be a comma-separated explicit list of cms-ops-<name> SANs")
operator_claims = claims.get("operators", {})
if operator_claims.get("san_pattern") != "cms-ops-<name>":
    fail("step-ca/claims.json does not declare the cms-ops-<name> operator SAN pattern")
if operator_claims.get("role_env") != {"ops-ro": "CMS_ADMIN_MTLS_OPS_RO_SANS", "ops-admin": "CMS_ADMIN_MTLS_OPS_ADMIN_SANS"}:
    fail("step-ca/claims.json operator role env names disagree with the control admin SAN allowlists")
for role_name in ("ops-ro", "ops-admin"):
    if not operator_claims.get("roles", {}).get(role_name):
        fail(f"step-ca/claims.json does not declare the operator role {role_name}")
for name in ("gateway", "auth", "control", "bank", "classroom", "submission", "judge-broker", "generator"):
    env = services[name].get("environment") or {}
    for key, value in (
        ("CMS_VALKEY_CA_FILE", "/var/lib/cms-learn/tls/current/ca.crt"),
        ("CMS_VALKEY_CERT_FILE", "/var/lib/cms-learn/tls/current/tls.crt"),
        ("CMS_VALKEY_KEY_FILE", "/var/lib/cms-learn/tls/current/tls.key"),
        ("CMS_VALKEY_SERVER_NAME", "valkey"),
        ("CMS_NATS_CA_FILE", "/var/lib/cms-learn/tls/current/ca.crt"),
        ("CMS_NATS_CERT_FILE", "/var/lib/cms-learn/tls/current/tls.crt"),
        ("CMS_NATS_KEY_FILE", "/var/lib/cms-learn/tls/current/tls.key"),
        ("CMS_NATS_SERVER_NAME", "nats"),
    ):
        if env.get(key) != value:
            fail(f"{name} does not set {key}={value}")
for name in ("auth", "control", "bank", "gateway"):
    env = services[name].get("environment") or {}
    if env.get("CMS_VALKEY_PASSWORD_FILE") != "/run/secrets/valkey_password":
        fail(f"{name} does not set CMS_VALKEY_PASSWORD_FILE=/run/secrets/valkey_password")
    if "valkey_password" not in secret_sources(name):
        fail(f"{name} does not mount the valkey_password secret")
for name in ("nats", "valkey"):
    nets = set((services[name].get("networks") or {}).keys())
    if not {"app-net", "data-net"}.issubset(nets):
        fail(f"{name} must be reachable on app-net and data-net")
for name in ("gateway", "auth", "control", "bank", "classroom", "submission", "judge-broker", "generator"):
    env = services[name].get("environment") or {}
    if env.get("OTEL_EXPORTER_OTLP_ENDPOINT") != "http://otel-collector:4318":
        fail(f"{name} does not set OTEL_EXPORTER_OTLP_ENDPOINT=http://otel-collector:4318")
for collector_path in ("otel/collector-lean.yaml", "otel/collector-apm.yaml"):
    collector_cfg = read(collector_path)
    if "http:" not in collector_cfg or "endpoint: 0.0.0.0:4318" not in collector_cfg:
        fail(f"{collector_path} has no OTLP/HTTP receiver on 4318")
env_example = read(".env.example")
for needle, message in [
    ("CMS_ADMIN_MTLS_OPS_RO_SANS=", "deploy/.env.example must set CMS_ADMIN_MTLS_OPS_RO_SANS"),
    ("CMS_ADMIN_MTLS_OPS_ADMIN_SANS=", "deploy/.env.example must set CMS_ADMIN_MTLS_OPS_ADMIN_SANS"),
    ("GENERATOR_EXECUTION_MODE=delegate", "deploy/.env.example must set GENERATOR_EXECUTION_MODE=delegate"),
]:
    if needle not in env_example:
        fail(message)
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

# ── Restored Wave 6/7/17 invariants (mapped to ADRs 0086-0092) ──────────────────────────────────
# Garage layout, snapshots, secret bind-mounts, and v2 config
garage_vols = {v.get("target"): v for v in (services["garage"].get("volumes") or []) if isinstance(v, dict)}
snap_vol = garage_vols.get("/var/lib/garage/snapshots")
if not snap_vol or snap_vol.get("source") != "garage-snapshots" or snap_vol.get("read_only"):
    fail("garage snapshot directory is not on a writable volume for garage")
if not str(garage_vols.get("/run/garage-secrets/rpc_secret", {}).get("source", "")).endswith("secrets/garage.rpc"):
    fail("garage secrets are not bind-mounted from 0600 host files (rpc)")
if not str(garage_vols.get("/run/garage-secrets/admin_token", {}).get("source", "")).endswith("secrets/garage.admin"):
    fail("garage secrets are not bind-mounted from 0600 host files (admin)")
web_lines = []
in_web = False
for line in garage_toml.splitlines():
    stripped = line.strip()
    if stripped.startswith("["):
        in_web = stripped == "[s3_web]"
        continue
    if in_web:
        web_lines.append(stripped)
if not any(line.startswith("root_domain") for line in web_lines):
    fail("garage.toml [s3_web] is missing root_domain")

# NATS stream manifest completeness (5 streams, ADR 0091)
stream_names = sorted(stream.get("name") for stream in streams.get("streams", []))
expected_streams = sorted([
    "CMS_JUDGE_JOBS", "CMS_JUDGE_EVENTS", "CMS_CONTROL_EVENTS", "CMS_DOMAIN_EVENTS",
    "CMS_DLQ",
])
if stream_names != expected_streams:
    fail("nats/streams.json does not declare the 5 JetStream streams")
domain_stream = next((s for s in streams.get("streams", []) if s.get("name") == "CMS_DOMAIN_EVENTS"), {})
if "cms.domain.submission.source_delete" not in domain_stream.get("subjects", []):
    fail("CMS_DOMAIN_EVENTS is missing subject cms.domain.submission.source_delete")
if "cms.v1.SubmissionSourceDeleteEvent" not in domain_stream.get("payload_proto_types", []):
    fail("CMS_DOMAIN_EVENTS is missing payload type cms.v1.SubmissionSourceDeleteEvent")
for durable in ("domain-event-submission", "domain-event-classroom", "domain-event-bank",
                "domain-event-control", "domain-event-generator"):
    if durable not in domain_stream.get("consumer_defaults", {}).get("durable_examples", []):
        fail(f"CMS_DOMAIN_EVENTS does not declare durable consumer {durable}")
nats_bootstrap = read("stack-init/nats_bootstrap.py")
if '"subjects": stream["subjects"],' not in nats_bootstrap or "for stream in streams:" not in nats_bootstrap:
    fail("stack-init/nats_bootstrap.py does not apply every manifest stream subject")

# step-ca volume, STEPPATH, and healthcheck root path
step_ca_mounts = {v.get("target"): v.get("source", "") for v in (services["step-ca"].get("volumes") or []) if isinstance(v, dict)}
if step_ca_mounts.get("/home/step") != "step-ca-data":
    fail("step-ca data volume is not mounted at /home/step for USER step")
if "step-ca-data:/var/lib/step" in compose_raw or "STEPPATH: /var/lib/step" in compose_raw:
    fail("step-ca STEPPATH does not match the image's /home/step working directory")
if "/home/step/certs/root_ca.crt" not in " ".join(str(p) for p in ((services["step-ca"].get("healthcheck") or {}).get("test") or [])):
    fail("step-ca healthcheck does not use the /home/step root certificate path")

# obs-apm wiring in overlay
retention_service = services["signoz-retention"]
retention_mounts = {v.get("target"): v.get("source", "") for v in (retention_service.get("volumes") or []) if isinstance(v, dict)}
retention_entry = " ".join(str(p) for p in ((retention_service.get("entrypoint") or []) + (retention_service.get("command") or [])))
if "/etc/cms-learn/retention.sql" not in retention_mounts or "apply-retention.sh" not in retention_entry:
    fail("signoz-retention does not apply the mounted retention.sql")
signoz_env = services["signoz"].get("environment") or {}
if "clickhouse:9000" not in str(signoz_env.get("SIGNOZ_TELEMETRYSTORE_CLICKHOUSE_DSN", "")) or signoz_env.get("SIGNOZ_TELEMETRYSTORE_PROVIDER") != "clickhouse":
    fail("obs-apm SigNoz is not wired to ClickHouse (SIGNOZ_TELEMETRYSTORE_CLICKHOUSE_DSN)")
migrator = services["signoz-schema-migrator"]
migrator_cmd = " ".join(str(p) for p in ((migrator.get("entrypoint") or []) + (migrator.get("command") or [])))
if "signoz-schema-migrator sync" not in migrator_cmd or "clickhouse:9000" not in migrator_cmd:
    fail("obs-apm schema migrations are not wired (signoz-schema-migrator)")
if not any(isinstance(sec, dict) and sec.get("source") == "clickhouse_password" for sec in (migrator.get("secrets") or [])):
    fail("obs-apm schema migrations are not wired (signoz-schema-migrator)")
signoz_deps = services["signoz"].get("depends_on") or {}
if (signoz_deps.get("signoz-schema-migrator") or {}).get("condition") != "service_completed_successfully":
    fail("signoz does not wait for schema migrations")

# Backup PGDATA, WAL-G retention, restic custody, garage meta snapshot, markers, restore drill
db_env_all = services["database"].get("environment") or {}
bkp_env_all = services["backup"].get("environment") or {}
if db_env_all.get("PGDATA") != bkp_env_all.get("PGDATA") or bkp_env_all.get("PGDATA") != "/var/lib/postgresql/data/pgdata":
    fail("backup PGDATA does not match the database PGDATA")
basebackup = read("backup/wal-g-basebackup.sh")
if "wal-g backup-push" not in basebackup:
    fail("wal-g-basebackup.sh does not run wal-g backup-push")
if 'PITR_RETENTION_DAYS="${PITR_RETENTION_DAYS:-30}"' not in basebackup or 'MONTHLY_RETENTION_DAYS="${MONTHLY_RETENTION_DAYS:-90}"' not in basebackup:
    fail("WAL-G retention is not 30d PITR / 90d monthly")
if "delete retain" in basebackup or "find-full" in basebackup:
    fail("WAL-G retention uses backup counts instead of time-based delete before")
if "wal-g delete before FIND_FULL" not in basebackup:
    fail("WAL-G delete before does not use FIND_FULL")
if "date -u +%d" in basebackup or "RUN_MONTHLY" not in basebackup:
    fail("monthly WAL-G archive only runs on day 01 and can skip a month")
restic_repo = str(bkp_env_all.get("RESTIC_REPOSITORY", ""))
repo_url = restic_repo[3:] if restic_repo.startswith("s3:") else restic_repo
repo_host = (urlparse(repo_url).hostname or "").lower()
if not repo_host or repo_host in ("garage", "garage-tls", "localhost", "127.0.0.1"):
    fail("restic target is not distinct from the Garage cluster")
for needle, msg in [
    ('"$GARAGE_META_DIR"', "Garage meta is not included in the restic snapshot"),
    ('"$GARAGE_SNAPSHOTS_DIR"', "Garage meta snapshot directory is not included in the restic snapshot"),
    ("meta snapshot", "Garage metadata is copied live without a consistent meta snapshot"),
]:
    if needle not in restic_script:
        fail(msg)
if "GARAGE_SNAPSHOTS_DIR" not in bkp_env_all:
    fail("backup does not configure GARAGE_SNAPSHOTS_DIR")
for target in ("/var/lib/garage/data", "/var/lib/garage/meta", "/var/lib/garage/snapshots"):
    mount = bkp_mounts.get(target)
    if not mount or not mount.get("read_only"):
        if target.endswith("snapshots"):
            fail("backup does not mount the garage snapshot directory read-only")
        label = "garage-meta" if target.endswith("meta") else "Garage data"
        fail(f"backup does not mount {label} read-only for restic")
backup_df_text = read("backup/Dockerfile")
if "dxflrs/garage:v2.1.0@sha256:" not in backup_df_text or "COPY --from=garage /garage" not in backup_df_text:
    fail("backup does not wire the garage CLI for a consistent meta snapshot")
bkp_mount_sources = {v.get("source", ""): v.get("target", "") for v in (services["backup"].get("volumes") or []) if isinstance(v, dict)}
if not any(str(s).endswith("garage/garage.toml") for s in bkp_mount_sources):
    fail("backup does not wire the garage CLI for a consistent meta snapshot")
for needed in ("garage_rpc_secret", "garage_admin_token"):
    if needed not in secret_sources("backup"):
        fail("backup does not wire the garage CLI for a consistent meta snapshot")
if "take_backup 1" not in run_sh or "another backup run holds the single-flight lock" not in run_sh:
    fail("backup one-shot mode silently skips when the lock is held")
if "last-monthly" not in run_sh or "RUN_MONTHLY" not in run_sh:
    fail("monthly archive detection does not use the last-monthly marker")
if "last-success" not in run_sh:
    fail("backup run does not write the health success marker")
if "last-failure" not in run_sh:
    fail("backup run does not write the failure marker")
for db_name in contract.get("restore_drill", {}).get("logical_databases", []):
    if db_name not in drill:
        fail(f"restore drill does not check all six logical databases (missing {db_name})")
if "GARAGE_META_DIR" not in drill or '-d "$restored_meta"' not in drill:
    fail("restore drill does not verify garage-meta")
if '-d "$restored_snapshots"' not in drill:
    fail("restore drill does not verify the garage snapshot directory")
if "recovery.signal" not in drill or "recovery_target_time" not in drill or "restore_command" not in drill:
    fail("restore drill does not perform a real PITR restore (backup-fetch + recovery target + WAL replay)")
if "RTO_DEADLINE_SECONDS" not in drill or "RTO measured" not in drill or "1800" not in drill:
    fail("restore drill does not measure RTO against the deadline")
if 'rm -rf "$GARAGE_RESTORE_DIR"' not in drill:
    fail("restore drill cleanup does not remove GARAGE_RESTORE_DIR")
if "require_drill_env" not in drill:
    fail("restore drill preflight does not check its required environment")
if "OnCalendar=weekly" not in read("backup/cms-restore-drill.timer"):
    fail("restore drill has no weekly timer schedule")
drill_service = read("backup/cms-restore-drill.service")
if "User=cms-drill" not in drill_service or "EnvironmentFile=" not in drill_service:
    fail("restore drill service does not run as an unprivileged user with EnvironmentFile")
if "RESTORE_DRILL_UNLOCKED=1" in code_only(drill_service):
    fail("restore drill service hardcodes RESTORE_DRILL_UNLOCKED=1")

# Shared WAL-G install routine
postgres_df = read("postgres/Dockerfile")
if "install-walg.sh" not in postgres_df or "install-walg.sh" not in backup_df_text:
    fail("postgres and backup Dockerfiles do not share the pinned WAL-G install routine")
if postgres_df.count("github.com/wal-g") + backup_df_text.count("github.com/wal-g") > 0:
    fail("postgres and backup Dockerfiles duplicate the WAL-G download block")
walg_install = read("walg/install-walg.sh")
if "WALG_VERSION" not in walg_install or "sha256sum -c" not in walg_install:
    fail("the shared WAL-G install routine does not verify the pinned checksum")

# Bootstrap SQL contract
bootstrap_svc = services["db-bootstrap"]
bootstrap_mounts = {v.get("target"): v.get("source", "") for v in (bootstrap_svc.get("volumes") or []) if isinstance(v, dict)}
if "/bootstrap/roles.sql" not in bootstrap_mounts or "/migrations" not in bootstrap_mounts:
    fail("db-bootstrap does not mount roles.sql and the service migrations")
bootstrap_script = read("postgres/bootstrap.sh")
if '\\set %s_password' not in bootstrap_script or '\\i %s' not in bootstrap_script:
    fail("bootstrap script does not pass roles.sql variables via stdin \\set and \\i")
if "schema_migrations" not in bootstrap_script:
    fail("bootstrap script has no migration ledger/idempotency")
if "partial role set" not in bootstrap_script or "to_regrole('cms_${role}')" not in bootstrap_script:
    fail("bootstrap script does not check all roles before applying roles.sql")

# Wave 7/17 service wiring & endpoints (updated for ADRs 0086-0092)
for name in ("auth", "control", "bank", "classroom", "submission", "gateway", "judge-broker", "generator"):
    if (services[name].get("environment") or {}).get("CMS_ASSERTION_ISSUER") != "cms-auth":
        fail(f"{name} does not set CMS_ASSERTION_ISSUER=cms-auth")
endpoint_expectations = {
    "control": {"CMS_AUTH_ENDPOINT": "https://auth:8443"},
    "bank": {"CMS_AUTH_ENDPOINT": "https://auth:8443"},
    "classroom": {"CMS_AUTH_ENDPOINT": "https://auth:8443", "CMS_SUBMISSION_ENDPOINT": "https://submission:8443"},
    "submission": {"CMS_AUTH_ENDPOINT": "https://auth:8443", "CMS_BANK_ENDPOINT": "https://bank:8443", "CMS_CLASSROOM_ENDPOINT": "https://classroom:8443"},
    "gateway": {
        "CMS_GATEWAY_AUTH_ENDPOINT": "https://auth:8443",
        "CMS_GATEWAY_BANK_ENDPOINT": "https://bank:8443",
        "CMS_GATEWAY_CLASSROOM_ENDPOINT": "https://classroom:8443",
        "CMS_GATEWAY_SUBMISSION_ENDPOINT": "https://submission:8443",
        "CMS_GATEWAY_ADMIN_ENDPOINT": "https://control:8443",
    },
    "generator": {"CMS_AUTH_ENDPOINT": "https://auth:8443", "CMS_BANK_ENDPOINT": "https://bank:8443", "CMS_CONTROL_ENDPOINT": "https://control:8443"},
}
for name, expected in endpoint_expectations.items():
    env = services[name].get("environment") or {}
    for var, val in expected.items():
        if env.get(var) != val:
            fail(f"{name} does not set {var} to {val}")

auth_env = services["auth"].get("environment") or {}
if auth_env.get("CMS_AUTH_SIGNING_KID") != "cms-auth-k1":
    fail("auth does not set CMS_AUTH_SIGNING_KID to the configured signing kid")
if not str(auth_env.get("CMS_AUTH_WEBAUTHN_ORIGIN", "")).startswith("https://"):
    fail("auth does not set CMS_AUTH_WEBAUTHN_ORIGIN to an https origin")
if auth_env.get("CMS_AUTH_DB_MAX_CONNECTIONS") != "20":
    fail("auth does not set CMS_AUTH_DB_MAX_CONNECTIONS=20")
if control_env.get("CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE") != "/run/secrets/audit_checkpoint_signing_key":
    fail("control does not mount the audit checkpoint signing key at /run/secrets/audit_checkpoint_signing_key")
if "audit_checkpoint_signing_key" not in secret_sources("control"):
    fail("control does not mount the audit_checkpoint_signing_key secret")
if control_env.get("CMS_CONTROL_AUDIT_DATABASE_URL") != "postgres://cms_control_audit_writer@database:5432/cms_control?sslmode=verify-full&sslrootcert=/var/lib/cms-learn/tls/current/ca.crt":
    fail("control does not set CMS_CONTROL_AUDIT_DATABASE_URL to the audit writer role")
if "auth_seal_master_key: { file: ./secrets/auth_seal_master_key }" not in compose_raw:
    fail("docker-compose.yml does not declare auth_seal_master_key from ./secrets/auth_seal_master_key")
if "control_seal_master_key: { file: ./secrets/control_seal_master_key }" not in compose_raw:
    fail("docker-compose.yml does not declare control_seal_master_key from ./secrets/control_seal_master_key")
if "AUTH_DB_MAX_CONNECTIONS=20" not in read(".env.example"):
    fail("deploy/.env.example does not set AUTH_DB_MAX_CONNECTIONS=20")
if "generator_seal_key" not in read(".env.example") or "\nGENERATOR_SEAL_KEY=" in read(".env.example"):
    fail("deploy/.env.example must document generator_seal_key secret file without plaintext GENERATOR_SEAL_KEY=")
gw_env = services["gateway"].get("environment") or {}
if gw_env.get("CMS_GATEWAY_IO_THREADS") != "2":
    fail("gateway does not set CMS_GATEWAY_IO_THREADS=2")
if gw_env.get("CMS_GATEWAY_WORKERS") != "8":
    fail("gateway does not set CMS_GATEWAY_WORKERS=8")

def raw_service(svc_name):
    m = re.search(rf"^  {re.escape(svc_name)}:\n(.*?)(?=^  [a-z0-9-]+:\n|^volumes:\n|\Z)", compose_raw, re.M | re.S)
    return m.group(1) if m else ""

for name in ("submission", "judge-broker"):
    if not re.search(r"^      CMS_NATS_URL: tls://nats:4222$", raw_service(name), re.M):
        fail(f"{name} does not set CMS_NATS_URL explicitly in its own environment block")
if (judge_broker.get("command") or []) != ["--mode", "nats", "--role", "broker"]:
    fail("judge-broker does not run in NATS broker mode")
if (judge_runner.get("command") or []) != ["--mode", "nats", "--role", "runner"]:
    fail("judge-runner does not run in NATS runner mode")
if str((judge_broker.get("environment") or {}).get("CMS_JUDGE_ACK_WAIT_MS", "")) != "180000":
    fail("judge-broker does not set CMS_JUDGE_ACK_WAIT_MS=180000")
if str((judge_broker.get("environment") or {}).get("CMS_S3_REGION", "")) != "us-east-1":
    fail("judge-broker does not set CMS_S3_REGION=us-east-1")
if str(runner_env.get("CMS_JUDGE_NSJAIL_PATH", "")) != "/usr/sbin/nsjail":
    fail("judge-runner does not set CMS_JUDGE_NSJAIL_PATH=/usr/sbin/nsjail")
runner_tmpfs = dict(tmpfs_entries(judge_runner))
if "/var/lib/isolate" in runner_tmpfs or "/run/isolate" in runner_tmpfs:
    fail("judge-runner still mounts the retired isolate tmpfs paths")
if "/tmp" not in runner_tmpfs:
    fail("judge-runner has no writable /tmp tmpfs for nsjail")
for name in ("judge-broker", "judge-runner"):
    hc = " ".join(str(p) for p in ((services[name].get("healthcheck") or {}).get("test") or []))
    if "test -f" not in hc or "/run/cmslearn/judge-ready" not in hc:
        fail(f"{name} healthcheck does not probe the ready marker /run/cmslearn/judge-ready")
gen_hc = " ".join(str(p) for p in ((services["generator"].get("healthcheck") or {}).get("test") or []))
if "test -f" not in gen_hc or "/run/cmslearn/generator-ready" not in gen_hc or "/dev/tcp/" in gen_hc:
    fail("generator healthcheck does not probe the ready marker /run/cmslearn/generator-ready")
if not str(gen_env.get("CMS_GENERATOR_COMMIT", "")).strip():
    fail("generator does not set CMS_GENERATOR_COMMIT")
if gen_env.get("CMS_GENERATOR_WORKER") != "/usr/local/bin/cms_generate":
    fail("generator does not set CMS_GENERATOR_WORKER=/usr/local/bin/cms_generate")
if gen_env.get("CMS_GENERATOR_READY_FILE") != "/run/cmslearn/generator-ready":
    fail("generator does not set CMS_GENERATOR_READY_FILE=/run/cmslearn/generator-ready")
if not re.match(r"^postgres://cms_generator_app@database:5432/cms_generator\?", str(gen_env.get("DATABASE_URL", ""))):
    fail("generator DATABASE_URL does not name cms_generator")
for target in ("database", "nats", "garage-tls", "llm-egress-proxy", "auth", "bank", "control", "step-ca-issuer"):
    if ((services["generator"].get("depends_on") or {}).get(target) or {}).get("condition") != "service_healthy":
        fail(f"generator does not depend on {target} healthy")
if ((services["submission"].get("depends_on") or {}).get("garage-tls") or {}).get("condition") != "service_healthy":
    fail("submission does not depend on garage-tls healthy")
for name in ("control", "bank", "classroom", "submission", "generator"):
    if ((services[name].get("depends_on") or {}).get("auth") or {}).get("condition") != "service_healthy":
        fail(f"{name} does not depend on auth healthy")
readme_text = read("README.md")
for needle, msg in [
    ("control.pgpass carries both cms_control_app and cms_control_audit_writer lines", "README.md does not document the control.pgpass audit-writer line"),
    ("generator_seal_key", "README.md does not document generator_seal_key"),
    ("CMS_GENERATOR_READY_FILE=/run/cmslearn/generator-ready", "README.md does not document the generator ready marker"),
    ("CMS_JUDGE_READY_FILE=/run/cmslearn/judge-ready", "README.md does not document the judge ready marker"),
    ("CMS_AUTH_SEAL_MASTER_KEY=/run/secrets/auth_seal_master_key", "README.md does not document the auth seal env"),
    ("CMS_CONTROL_SEAL_MASTER_KEY=/run/secrets/control_seal_master_key", "README.md does not document the control seal env"),
    ("CMS_ADMIN_MTLS_OPS_RO_SANS", "README.md does not document the operator SAN allowlists"),
    ("CMS_VALKEY_PASSWORD_FILE=/run/secrets/valkey_password", "README.md does not document the Valkey password env"),
    ("CMS_GENERATOR_EXECUTION_MODE", "README.md does not document the generator execution mode"),
    ("OTEL_EXPORTER_OTLP_ENDPOINT=http://otel-collector:4318", "README.md does not document the OTLP HTTP endpoint"),
]:
    if needle not in readme_text:
        fail(msg)
note("restored Wave 6/7/17 invariants verified alongside ADRs 0086-0092")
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
  DEPLOYMENT_ENV=staging PATH="$work/bin:$PATH"
[ "$rc" -ne 0 ] || fail "restore drill preflight accepted missing drill environment"
grep -q 'WALG_S3_PREFIX is required' <<<"$out" || fail "restore drill refusal does not name WALG_S3_PREFIX"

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
        *logs_v2*|*signoz_index_v3*) echo "CREATE TABLE x (ts DateTime) ENGINE = MergeTree ORDER BY ts TTL toDateTime(ts) + INTERVAL 14 DAY" ;;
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
