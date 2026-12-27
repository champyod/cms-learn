#!/usr/bin/env bash
# Deployment gate for the single-server contract (backend-spec section 8, ADR 0084, ADR 0085).
#
# All deploy inputs are read from DEPLOY_DIR (default: <repo>/deploy), so a staged tree with a
# planted defect is judged on the staged files. Docker is required: the real compose file must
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
expect_guard_refusal "obs-unknown" "production" \
  "obs-guard: unknown COMPOSE_PROFILES entry 'obs-unknown'; allowed profiles are obs-lean and obs-apm" "unknown profile"

example_profiles="$(sed -n 's/^COMPOSE_PROFILES=//p' "$deploy/.env.example" | head -1)"
run_guard "$example_profiles" "production" >/dev/null \
  || fail "deploy/.env.example does not select exactly one valid observability profile"

# ── 2. render a throwaway env file from the tracked example and validate the real compose ──────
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

compose_common() {
  docker compose -p cms-deploy-gate --env-file "$work/test.env" -f "$deploy/docker-compose.yml" "$@"
}

note "compose config validates for obs-lean, obs-apm, bootstrap, and all profiles together"
compose_common --profile obs-lean config -q || fail "compose config is invalid for obs-lean"
compose_common --profile obs-apm config -q || fail "compose config is invalid for obs-apm"
compose_common --profile bootstrap config -q || fail "compose config is invalid for bootstrap"
compose_common --profile obs-lean --profile obs-apm --profile bootstrap config --format json > "$work/config.json" \
  || fail "compose config could not be rendered for the combined profile check"

# ── 3. static contract assertions over the rendered config and the deploy tree ──────────────────
python3 - "$work/config.json" "$deploy" <<'PY'
import json
import re
import sys
from pathlib import Path
from urllib.parse import urlparse

config = json.loads(Path(sys.argv[1]).read_text())
deploy = Path(sys.argv[2])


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


services = config.get("services", {})

required_files = [
    "docker-compose.yml",
    ".env.example",
    "obs-guard.sh",
    "Caddyfile",
    "edge-exemptions.json",
    "observability.json",
    "README.md",
    "backup/contract.json",
    "backup/Dockerfile",
    "backup/run.sh",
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
    "valkey/valkey.conf",
    "nats/nats.conf",
    "nats/streams.json",
    "postgres/postgresql.conf",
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
note("required deploy files present")

required_services = [
    "proxy", "crowdsec", "step-ca", "step-ca-issuer", "garage", "valkey", "nats",
    "database", "db-bootstrap", "obs-guard", "backup", "gateway", "auth", "control",
    "bank", "classroom", "submission", "judge", "generator",
    "otel-collector-lean", "otel-collector-apm", "victoriametrics", "victorialogs",
    "victoriatraces", "grafana", "signoz", "clickhouse", "signoz-otel-collector",
    "signoz-retention", "signoz-schema-migrator",
]
for name in required_services:
    if name not in services:
        fail(f"service {name} is missing from docker-compose.yml")
note("single-server topology services present")

# ── image pinning: every declared image is digest-pinned; every built Dockerfile FROM is pinned ──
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
            if "@sha256:" not in line:
                fail(f"service {name} build Dockerfile has an unpinned FROM line: {line}")
    elif image is None:
        fail(f"service {name} has neither a digest-pinned image nor a build section")

compose_text = (deploy / "docker-compose.yml").read_text()
if "docker.sock" in compose_text:
    fail("a service mounts docker.sock; zero docker.sock is the contract")
for path in [deploy / "proxy" / "Dockerfile", deploy / "postgres" / "Dockerfile", deploy / "backup" / "Dockerfile", deploy / "services" / "Dockerfile"]:
    if path.is_file() and "docker.sock" in path.read_text():
        fail(f"{path.name} references docker.sock")
note("every image is digest-pinned or built from a digest-pinned base; zero docker.sock")

# ── hardening, limits, tmpfs writability, healthchecks, depends_on ──────────────────────────────
ALLOWED_CAPS = {
    "judge": {"SYS_ADMIN", "SYS_CHROOT", "SETUID", "SETGID", "CHOWN", "DAC_OVERRIDE", "FOWNER", "NET_ADMIN", "SETFCAP"},
    "step-ca-issuer": {"CHOWN", "DAC_OVERRIDE", "FOWNER"},
    "valkey": {"SETUID", "SETGID", "CHOWN"},
}


def caps_of(svc):
    value = svc.get("cap_add") or []
    if isinstance(value, str):
        return {part for part in re.split(r"[,\s]+", value) if part}
    return set(value)


def has_no_new_privileges(svc):
    return any("no-new-privileges:true" in str(item) for item in (svc.get("security_opt") or []))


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
        else:
            mode = next((part.split("=", 1)[1] for part in run_options if part.startswith("mode=")), "")
            if mode not in ("1777", "0o1777"):
                fail(f"{name} tmpfs /run/cmslearn is not writable by the non-root service user")

for name, message in [
    ("proxy", "proxy has no /tmp tmpfs for the internal CA truststore install"),
    ("db-bootstrap", "db-bootstrap has no /tmp tmpfs for mktemp under read_only"),
    ("crowdsec", "crowdsec has no /tmp tmpfs"),
]:
    if "/tmp" not in tmpfs_options(services[name]):
        fail(message)

judge = services["judge"]
if judge.get("cgroup") != "host":
    fail("judge does not set cgroup: host for nsjail accounting")
if not any("seccomp:unconfined" in str(item) for item in (judge.get("security_opt") or [])):
    fail("judge does not set seccomp:unconfined for nsjail clone flags")
if not any("apparmor=unconfined" in str(item) for item in (judge.get("security_opt") or [])):
    fail("judge does not set apparmor=unconfined for nsjail MS_PRIVATE mounts")

required_health = [
    "proxy", "crowdsec", "step-ca", "step-ca-issuer", "garage", "valkey", "nats", "database", "backup",
    "gateway", "auth", "control", "bank", "classroom", "submission", "judge", "generator",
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

for name, svc in services.items():
    if name == "obs-guard":
        continue
    deps = svc.get("depends_on") or {}
    guard = deps.get("obs-guard")
    if not isinstance(guard, dict) or guard.get("condition") != "service_completed_successfully":
        fail(f"{name} does not wait for obs-guard (condition service_completed_successfully)")
if services["obs-guard"].get("restart") not in ("no", False):
    fail("obs-guard must exit without restart so a bad profile aborts startup")
note("every service is hardened, limited, non-root safe, healthchecked, gated by obs-guard, and dependencies wait for health")

# ── network topology ────────────────────────────────────────────────────────────────────────────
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
proxy_ports = ports_seen.get("proxy", set())
for needed in ("80", "443"):
    if needed not in proxy_ports:
        fail(f"proxy does not publish port {needed}")
networks = config.get("networks", {})
if not ((networks.get("internal") or {}).get("internal") is True):
    fail("the internal network is not marked internal: true")
judge_networks = set((services["judge"].get("networks") or {}).keys())
if judge_networks != {"internal"}:
    fail("judge can reach the internet (its networks must be internal only)")
for name in ("gateway", "judge"):
    svc = services[name]
    env = svc.get("environment") or {}
    bad = [key for key in env if key in ("DATABASE_URL", "PGPASSWORD", "PGPASSFILE")]
    bad += [key for key in env if key.startswith("CMS_DB_") or key.endswith("_DB_PASSWORD")]
    if bad or svc.get("secrets"):
        fail(f"{name} holds database credentials")
note("only proxy is public, internal has no gateway, judge is internal-only, gateway and judge hold zero DB credentials")

# ── step-ca: per-service identities, real init flow, issuance/renewal ───────────────────────────
claims = json.loads(read("step-ca/claims.json"))
leaf = int(claims.get("leaf_ttl_hours", 0))
renew = int(claims.get("renew_interval_hours", 999))
declared = claims.get("claims", {})
if leaf != 24 or declared.get("defaultTLSCertDuration") != "24h" or declared.get("maxTLSCertDuration") != "24h":
    fail("step-ca leaf certificates are not 24h (claims.json default/max TLSCertDuration)")
if renew >= leaf or renew <= 0:
    fail("step-ca renewal interval does not run before the 24h leaf expiry")
identities = claims.get("services", {})
app_services = ["gateway", "auth", "control", "bank", "classroom", "submission", "judge", "generator"]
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
if "exec step-ca" not in init_script:
    fail("step-ca bootstrap does not start step-ca")
update_part = init_script.split("step ca provisioner update", 1)[-1]
if "--provisioner-password-file" in update_part:
    fail("step-ca bootstrap uses a nonexistent provisioner update flag")
if '--ca-config "$CA_CONFIG"' not in update_part:
    fail("step-ca bootstrap does not pass --ca-config to provisioner update")
step_ca_mounts = {
    volume.get("target"): volume.get("source", "")
    for volume in (services["step-ca"].get("volumes") or [])
    if isinstance(volume, dict)
}
if step_ca_mounts.get("/home/step") != "step-ca-data":
    fail("step-ca data volume is not mounted at /home/step for USER step")
if "step-ca-data:/var/lib/step" in compose_text or "STEPPATH: /var/lib/step" in compose_text:
    fail("step-ca STEPPATH does not match the image's /home/step working directory")
if "/home/step/certs/root_ca.crt" not in " ".join(str(p) for p in ((services["step-ca"].get("healthcheck") or {}).get("test") or [])):
    fail("step-ca healthcheck does not use the /home/step root certificate path")

issue_script = read("step-ca/issue-certs.sh")
if "step ca certificate" not in issue_script or "--not-after 24h" not in issue_script or "sleep" not in issue_script:
    fail("no certificate issuance/renewal loop for per-service identities")
if 'issue_one "$service" ||' in issue_script:
    fail("issue-certs.sh masks issuance failures instead of aborting")
if "chown -R" not in issue_script:
    fail("issue-certs.sh does not chown leaf certificates to the service uid")
if "/var/lib/step" in issue_script:
    fail("issue-certs.sh uses the wrong step-ca home path")
if (services["step-ca-issuer"].get("cap_add") or []) != ["CHOWN", "DAC_OVERRIDE", "FOWNER"]:
    fail("step-ca-issuer adds back the capability its job needs: CHOWN")
for svc in app_services:
    if svc not in issue_script:
        fail(f"certificate issuance loop does not cover {svc}")
    expected_identity = identities.get(svc)
    env = services[svc].get("environment") or {}
    if env.get("CMS_MTLS_IDENTITY") != expected_identity:
        fail(f"{svc} does not declare its own mTLS identity ({expected_identity})")
    tls_mounts = [
        volume for volume in (services[svc].get("volumes") or [])
        if isinstance(volume, dict) and volume.get("target") == "/var/lib/cms-learn/tls"
    ]
    if not tls_mounts or not tls_mounts[0].get("read_only"):
        fail(f"{svc} does not mount its own step-ca leaf certificate volume read-only")
    source = tls_mounts[0].get("source")
    if source != f"step-ca-cert-{svc}":
        fail(f"{svc} does not mount its own step-ca leaf certificate volume (found {source})")
    if not env.get("CMS_MTLS_CERT_FILE") or not env.get("CMS_MTLS_KEY_FILE") or not env.get("CMS_MTLS_CA_FILE"):
        fail(f"{svc} does not declare its mTLS certificate paths")

sources = []
for svc in app_services:
    for volume in services[svc].get("volumes") or []:
        if isinstance(volume, dict) and volume.get("target") == "/var/lib/cms-learn/tls":
            sources.append(volume.get("source"))
if len(sources) != len(set(sources)):
    shared = next(source for source in sources if sources.count(source) > 1)
    fail(f"shared step-ca leaf certificate volume across services: {shared}")
if "step-ca-issuer" not in services or not (services["step-ca-issuer"].get("volumes") or []):
    fail("step-ca-issuer service does not distribute per-service certificates")
note("step-ca has real init + 24h claims, per-service identities/cert volumes, and a 12h renewal loop")

# ── edge: Caddy + CrowdSec LAPI + bouncer + appsec-virtual-patching + exemptions ───────────────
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

caddy = read("Caddyfile")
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
]:
    if needle not in caddy:
        fail(message)
if re.search(r"^\s*appsec_fail_open\b", caddy, re.M):
    fail("Caddyfile sets appsec_fail_open; AppSec body inspection must remain fail closed")
    if needle not in caddy:
        fail(message)

fallback = block_after(caddy, "\thandle {")
if not re.search(r"^\s*crowdsec\s*$", fallback, re.M):
    fail("the non-exempt Caddy handler does not apply the CrowdSec bouncer")
if not re.search(r"^\s*appsec\s*$", fallback, re.M):
    fail("the non-exempt Caddy handler never invokes the appsec directive")
if "crowdsec" not in fallback:
    fail("the non-exempt Caddy handler does not apply CrowdSec AppSec")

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
note("Caddy runs crowdsec bouncer + appsec on non-exempt routes; exempt routes keep bouncer + compensations; hidden 404 ordered")

# ── backing services ────────────────────────────────────────────────────────────────────────────
garage_toml = read("garage/garage.toml")
if "[s3_api]" not in garage_toml or 'api_bind_addr = "[::]:3900"' not in garage_toml:
    fail("garage.toml does not configure the Garage S3 API on 3900")
if "replication_mode" in garage_toml:
    fail("garage.toml uses legacy replication_mode instead of replication_factor/consistency_mode")
if "replication_factor = 1" not in garage_toml or 'consistency_mode = "consistent"' not in garage_toml:
    fail("garage.toml does not configure replication_factor/consistency_mode for v2.1.0")
if 'metadata_snapshots_dir = "/var/lib/garage/snapshots"' not in garage_toml:
    fail("garage.toml does not set metadata_snapshots_dir to a writable path")
garage_vols = {
    volume.get("target"): volume
    for volume in (services["garage"].get("volumes") or [])
    if isinstance(volume, dict)
}
snap_vol = garage_vols.get("/var/lib/garage/snapshots")
if not snap_vol or snap_vol.get("source") != "garage-snapshots" or snap_vol.get("read_only"):
    fail("garage snapshot directory is not on a writable volume for garage")
backup_snap = {
    volume.get("target"): volume
    for volume in (services["backup"].get("volumes") or [])
    if isinstance(volume, dict)
}.get("/var/lib/garage/snapshots")
if not backup_snap or backup_snap.get("source") != "garage-snapshots" or not backup_snap.get("read_only"):
    fail("backup does not mount the garage snapshot directory read-only")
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
garage_mounts_cfg = {
    volume.get("target"): volume.get("source", "")
    for volume in (services["garage"].get("volumes") or [])
    if isinstance(volume, dict)
}
if not str(garage_mounts_cfg.get("/run/garage-secrets/rpc_secret", "")).endswith("secrets/garage.rpc"):
    fail("garage secrets are not bind-mounted from 0600 host files (rpc)")
if not str(garage_mounts_cfg.get("/run/garage-secrets/admin_token", "")).endswith("secrets/garage.admin"):
    fail("garage secrets are not bind-mounted from 0600 host files (admin)")
if any(s.get("source") in ("garage_rpc_secret", "garage_admin_token") for s in (services["garage"].get("secrets") or [])):
    fail("garage secrets are mounted world-readable through compose secrets")
if str(services["garage"].get("command") or "") == "" or "/garage" not in " ".join(str(p) for p in (services["garage"].get("command") or [])):
    fail("garage command does not invoke /garage with the config")
if str(services["garage"].get("user", "")) != "1001:1001":
    fail("garage does not run as uid 1001:1001; its 0600 secret files are owned by that uid")
garage_health = [str(part) for part in ((services["garage"].get("healthcheck") or {}).get("test") or [])]
if garage_health != ["CMD", "/garage", "-c", "/etc/garage/garage.toml", "status"]:
    fail("garage healthcheck does not exec /garage status without a shell (the Garage image has no /bin/sh)")
for name in ("bank", "classroom", "submission", "judge"):
    env = services[name].get("environment") or {}
    if env.get("CMS_S3_ENDPOINT") != "http://garage:3900":
        fail(f"{name} does not point at Garage S3 (http://garage:3900)")
if (services["generator"].get("environment") or {}).get("CMSLEARN_S3_ENDPOINT") != "http://garage:3900":
    fail("generator does not point at Garage S3 (CMSLEARN_S3_ENDPOINT=http://garage:3900)")

valkey_conf = read("valkey/valkey.conf")
if "maxmemory-policy allkeys-lfu" not in valkey_conf:
    fail("valkey does not enforce maxmemory-policy allkeys-lfu")
if "aclfile /run/secrets/valkey_acl" not in valkey_conf:
    fail("valkey does not load credentials from the mounted aclfile")
if "--requirepass" in " ".join(str(part) for part in (services["valkey"].get("command") or [])):
    fail("valkey passes its password in argv")
valkey_internal = re.search(r"^maxmemory\s+(\d+)mb\s*$", valkey_conf, re.M)
if not valkey_internal or int(valkey_internal.group(1)) * 1024 * 1024 >= memory_bytes("valkey"):
    fail("valkey internal maxmemory is not below its container memory limit")

nats_conf = read("nats/nats.conf")
if "jetstream {" not in nats_conf or "store_dir" not in nats_conf:
    fail("nats is not configured for JetStream")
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
stream_names = sorted(stream.get("name") for stream in streams.get("streams", []))
expected_streams = sorted([
    "CMS_JUDGE_JOBS", "CMS_JUDGE_EVENTS", "CMS_CONTROL_EVENTS", "CMS_DOMAIN_EVENTS",
    "CMS_GENERATOR_JOBS", "CMS_GENERATOR_CANCEL", "CMS_DLQ",
])
if stream_names != expected_streams:
    fail("nats/streams.json does not declare the 7 JetStream streams")
for name in app_services:
    env = services[name].get("environment") or {}
    if env.get("CMS_NATS_URL") != "nats://nats:4222":
        fail(f"{name} does not point at NATS JetStream (nats://nats:4222)")

database_dockerfile = read("postgres/Dockerfile")
if not re.search(r"FROM\s+postgres:18\.[0-9]+@sha256:[0-9a-f]{64}", database_dockerfile):
    fail("database build is not pinned to PostgreSQL 18 by digest")
postgres_conf = read("postgres/postgresql.conf")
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

for name in app_services:
    env = services[name].get("environment") or {}
    if env.get("OTEL_EXPORTER_OTLP_ENDPOINT") != "http://otel-collector:4317":
        fail(f"{name} does not export telemetry to otel-collector:4317")
note("Garage S3, Valkey, NATS JetStream, PostgreSQL 18, WAL archiving, and OTLP endpoint wired")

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
            fail(f"{profile} service {name} is missing from docker-compose.yml")
        profiles = svc.get("profiles") or []
        if profile not in profiles:
            fail(f"{name} is not assigned to the {profile} profile")
        if "obs-lean" in profiles and "obs-apm" in profiles:
            fail(f"{name} is assigned to both observability profiles")
    total = 0
    for name in list(spec.get("services", [])) + shared:
        svc = services.get(name)
        if not svc:
            fail(f"{profile} service {name} is missing from docker-compose.yml")
        total += memory_bytes(name)
    budget = int(spec.get("memory_budget_bytes", 0))
    if total > budget:
        fail(f"{profile} memory limit total {total} bytes exceeds the {spec.get('memory_budget_label')} budget ({budget} bytes)")
    collector = None
    for name, svc in services.items():
        if profile not in (svc.get("profiles") or []):
            continue
        for net in (svc.get("networks") or {}).values():
            if "otel-collector" in ((net or {}).get("aliases") or []):
                collector = name
    if collector is None:
        fail(f"{profile} does not provide the otel-collector:4317 alias")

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
    if endpoint not in lean_otel or exporter not in lean_otel:
        fail(f"obs-lean {signal} pipeline is not routed to {service}")
    if not pipeline_routes(lean_otel, signal, exporter):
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
    if table not in signoz_otel or "clickhouse:9000" not in signoz_otel:
        fail(f"obs-apm collector does not export {signal} to ClickHouse ({exporter})")
    if not pipeline_routes(signoz_otel, signal, exporter):
        fail(f"obs-apm collector does not export {signal} to ClickHouse ({exporter})")
if "${env:CLICKHOUSE_PASSWORD}" not in signoz_otel:
    fail("obs-apm collector is missing ClickHouse credentials")
if "CLICKHOUSE_PASSWORD" not in (services["signoz-otel-collector"].get("environment") or {}):
    fail("obs-apm collector is missing ClickHouse credentials")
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

retention_yaml = {}
for line in read("obs-apm/retention.yaml").splitlines():
    if ":" in line:
        key, value = line.split(":", 1)
        retention_yaml[key.strip()] = value.strip()
for key, days in [
    ("logs_days", apm["logs_retention_days"]),
    ("traces_days", apm["traces_retention_days"]),
    ("metrics_days", apm["metrics_retention_days"]),
]:
    actual = retention_yaml.get(key)
    if actual != str(days):
        fail(f"obs-apm {key.replace('_days', '')} retention is {actual}, expected {days}d")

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
retention_service = services["signoz-retention"]
retention_mounts = {
    volume.get("target"): volume.get("source", "")
    for volume in (retention_service.get("volumes") or [])
    if isinstance(volume, dict)
}
retention_entry = " ".join(str(part) for part in ((retention_service.get("entrypoint") or []) + (retention_service.get("command") or [])))
if "/etc/cms-learn/retention.sql" not in retention_mounts or "apply-retention.sh" not in retention_entry:
    fail("signoz-retention does not apply the mounted retention.sql")
retention_apply = read("obs-apm/apply-retention.sh")
if "system.tables" not in retention_apply or "SHOW CREATE TABLE" not in retention_apply or "TTL" not in retention_apply or "is missing" not in retention_apply:
    fail("signoz-retention does not verify system.tables TTL after applying retention.sql")
note("obs-lean and obs-apm are mutually exclusive, budgeted, routed per signal, and enforce 14d/30d retention")

# ── backups and PITR ────────────────────────────────────────────────────────────────────────────
contract = json.loads(read("backup/contract.json"))
pg = contract.get("postgres", {})
if int(pg.get("archive_timeout_seconds", 0)) != archive_timeout:
    fail(f"backup/contract.json archive_timeout_seconds is {pg.get('archive_timeout_seconds')} but postgresql.conf uses {archive_timeout}")
if int(pg.get("rpo_seconds", 999999)) > 300:
    fail("backup contract RPO exceeds 5 minutes (300s)")
if int(pg.get("rto_seconds", 999999)) > 1800:
    fail("backup contract RTO exceeds 30 minutes (1800s)")
if int(pg.get("pitr_retention_days", 0)) != 30 or int(pg.get("monthly_retention_days", 0)) != 90:
    fail("backup contract retention must be 30d PITR / 90d monthly")
if pg.get("encryption") != "pgp-public-key-only" or pg.get("private_key_location") != "offline":
    fail("backup contract does not require PGP public-key-only encryption with an offline private key")

for name in ("database", "backup"):
    env = services[name].get("environment") or {}
    for key, value in env.items():
        if key in ("WALG_PGP_KEY", "WALG_PGP_PRIVATE_KEY") or "private" in str(value).lower():
            fail(f"production host carries a WAL-G private key (env {key})")
        if key == "WALG_PGP_KEY_PATH" and "public" not in str(value):
            fail("WAL-G on production/backup hosts must use only the public key (WALG_PGP_KEY_PATH)")
    if not (env.get("WALG_PGP_KEY_PATH") or "").strip():
        fail(f"{name} does not configure WALG_PGP_KEY_PATH for public-key encryption")
for secret_name, secret in (config.get("secrets") or {}).items():
    text = f"{secret_name} {secret.get('file', '')}"
    if "private" in text.lower() or "pgp_key" in text.lower() and "public" not in text.lower():
        fail(f"a private key file is declared in compose secrets: {secret_name}")

basebackup = read("backup/wal-g-basebackup.sh")
database_env = services["database"].get("environment") or {}
backup_env = services["backup"].get("environment") or {}
if database_env.get("PGDATA") != backup_env.get("PGDATA"):
    fail("backup PGDATA does not match the database PGDATA")
if backup_env.get("PGDATA") != "/var/lib/postgresql/data/pgdata":
    fail("backup PGDATA does not match the database PGDATA")
if "wal-g backup-push" not in basebackup:
    fail("wal-g-basebackup.sh does not run wal-g backup-push")
if "PITR_RETENTION_DAYS=\"${PITR_RETENTION_DAYS:-30}\"" not in basebackup or "MONTHLY_RETENTION_DAYS=\"${MONTHLY_RETENTION_DAYS:-90}\"" not in basebackup:
    fail("WAL-G retention is not 30d PITR / 90d monthly")
if "delete retain" in basebackup or "find-full" in basebackup:
    fail("WAL-G retention uses backup counts instead of time-based delete before")
if "wal-g delete before" not in basebackup or "days ago" not in basebackup:
    fail("WAL-G retention is not time-based (delete before a date cutoff)")
if "wal-g delete before FIND_FULL" not in basebackup:
    fail("WAL-G delete before does not use FIND_FULL")
if "date -u +%d" in basebackup or "RUN_MONTHLY" not in basebackup:
    fail("monthly WAL-G archive only runs on day 01 and can skip a month")
if "public" not in basebackup or "private" not in basebackup:
    fail("wal-g-basebackup.sh does not refuse private key material on the production host")

restic_repo = str(backup_env.get("RESTIC_REPOSITORY", ""))
if not restic_repo:
    fail("backup does not configure RESTIC_REPOSITORY")
repo_url = restic_repo[3:] if restic_repo.startswith("s3:") else restic_repo
host = (urlparse(repo_url).hostname or "").lower()
garage_endpoint = str(backup_env.get("GARAGE_S3_ENDPOINT", "http://garage:3900"))
if not host or host in ("garage", "localhost", "127.0.0.1") or restic_repo == garage_endpoint:
    fail("restic target is not distinct from the Garage cluster")

restic_script = read("backup/restic-garage.sh")
if "restic backup" not in restic_script or "RESTIC_PASSWORD_FILE" not in restic_script:
    fail("restic Garage backup script does not encrypt with RESTIC_PASSWORD_FILE")
if "garage:3900" not in restic_script:
    fail("restic-garage.sh does not refuse a repository on the Garage cluster")
if "GARAGE_META_DIR" not in restic_script or '"$GARAGE_META_DIR"' not in restic_script:
    fail("Garage meta is not included in the restic snapshot")
if "GARAGE_SNAPSHOTS_DIR" not in restic_script or '"$GARAGE_SNAPSHOTS_DIR"' not in restic_script:
    fail("Garage meta snapshot directory is not included in the restic snapshot")
if "meta snapshot" not in restic_script:
    fail("Garage metadata is copied live without a consistent meta snapshot")
if "GARAGE_SNAPSHOTS_DIR" not in (services["backup"].get("environment") or {}):
    fail("backup does not configure GARAGE_SNAPSHOTS_DIR")
backup_df_text = read("backup/Dockerfile")
if "dxflrs/garage:v2.1.0@sha256:" not in backup_df_text or "COPY --from=garage /garage" not in backup_df_text:
    fail("backup does not wire the garage CLI for a consistent meta snapshot")
backup_mount_sources = {
    volume.get("source", ""): volume.get("target", "")
    for volume in (services["backup"].get("volumes") or [])
    if isinstance(volume, dict)
}
if not any(str(source).endswith("garage/garage.toml") for source in backup_mount_sources):
    fail("backup does not wire the garage CLI for a consistent meta snapshot")
backup_secrets = {s.get("source") for s in (services["backup"].get("secrets") or []) if isinstance(s, dict)}
for needed in ("garage_rpc_secret", "garage_admin_token"):
    if needed not in backup_secrets:
        fail("backup does not wire the garage CLI for a consistent meta snapshot")
if re.search(r"restic\s+(forget|prune|delete)", restic_script):
    fail("production restic backup runs forget/prune on the backup host")
if "OFFSITE_ACCESS_KEY_FILE" not in restic_script or "OFFSITE_SECRET_KEY_FILE" not in restic_script:
    fail("restic offsite backup reuses the Garage S3 credentials")
if "env -u AWS_ENDPOINT" not in restic_script:
    fail("restic offsite backup reuses the Garage S3 credentials")
backup_secrets = {s.get("source") for s in (services["backup"].get("secrets") or []) if isinstance(s, dict)}
for needed in ("offsite_s3_access_key_id", "offsite_s3_secret_access_key"):
    if needed not in backup_secrets:
        fail("restic offsite backup reuses the Garage S3 credentials")
for secret_name, secret in (config.get("secrets") or {}).items():
    if secret_name in ("offsite_s3_access_key_id", "offsite_s3_secret_access_key") and not secret.get("file"):
        fail("offsite S3 credential is not a mounted secret file")

prune_script = read("backup/restic-prune.sh")
if "OFFLINE_MAINTENANCE" not in prune_script or "RESTORE_DRILL_ISOLATED_HOST" not in prune_script:
    fail("offline restic prune script does not require the isolated host")
if "restic forget" not in prune_script or "--prune" not in prune_script:
    fail("offline restic prune script does not run restic forget --prune")

garage_mounts = {
    volume.get("target"): volume for volume in (services["backup"].get("volumes") or []) if isinstance(volume, dict)
}
for target in ("/var/lib/garage/data", "/var/lib/garage/meta"):
    mount = garage_mounts.get(target)
    if not mount or not mount.get("read_only"):
        label = "garage-meta" if target.endswith("meta") else "Garage data"
        fail(f"backup does not mount {label} read-only for restic")

run_sh = read("backup/run.sh")
restic_line = next((i for i, line in enumerate(run_sh.splitlines()) if "restic-garage.sh" in line and not line.lstrip().startswith("#")), None)
walg_line = next((i for i, line in enumerate(run_sh.splitlines()) if "wal-g-basebackup.sh" in line and not line.lstrip().startswith("#")), None)
if restic_line is None or walg_line is None or restic_line > walg_line:
    fail("Garage snapshot must complete before the PostgreSQL base backup")
if "flock -n" not in run_sh:
    fail("backup does not take a single-flight lock")
if 'exec 9>' in run_sh or ') 9>"$LOCK_FILE"' not in run_sh:
    fail("backup holds the single-flight lock across idle sleep")
if "take_backup 1" not in run_sh or "another backup run holds the single-flight lock" not in run_sh:
    fail("backup one-shot mode silently skips when the lock is held")
if "last-monthly" not in run_sh or "RUN_MONTHLY" not in run_sh:
    fail("monthly archive detection does not use the last-monthly marker")
if "last-success" not in run_sh:
    fail("backup run does not write the health success marker")
if "last-failure" not in run_sh:
    fail("backup run does not write the failure marker")

health_script = read("backup/health.sh")
if "last-success" not in health_script or "MAX_AGE_HOURS" not in health_script:
    fail("backup health does not fail on a stale success marker")
if "last-failure" not in health_script:
    fail("backup health does not fail after a newer failure marker")

drill = code_only(read("backup/restore-drill.sh"))
if "RESTORE_DRILL_ISOLATED_HOST" not in drill:
    fail("restore drill does not require the isolated verifier host")
if "RESTORE_DRILL_UNLOCKED" not in drill or "RESTORE_DRILL_OFFLINE_KEY_FILE" not in drill:
    fail("restore drill does not require the operator-unlocked offline key")
for db in contract.get("restore_drill", {}).get("logical_databases", []):
    if db not in drill:
        fail(f"restore drill does not check all six logical databases (missing {db})")
if "audit.audit_log" not in drill:
    fail("restore drill does not verify the audit hash chain")
if "closed" not in drill.lower():
    fail("restore drill does not check closed-account submissions")
if "source_sha256" not in drill or ("fetch_object_sha256" not in drill and "comm -23" not in drill):
    fail("restore drill does not compare DB source_sha256 with Garage object hashes")
if "GARAGE_META_DIR" not in drill or '-d "$restored_meta"' not in drill:
    fail("restore drill does not verify garage-meta")
if 'GARAGE_SNAPSHOTS_DIR="${GARAGE_SNAPSHOTS_DIR:-/var/lib/garage/snapshots}"' not in drill or '-d "$restored_snapshots"' not in drill:
    fail("restore drill does not verify the garage snapshot directory")
if "wal-g backup-fetch" not in drill or "recovery.signal" not in drill or "recovery_target_time" not in drill or "restore_command" not in drill:
    fail("restore drill does not perform a real PITR restore (backup-fetch + recovery target + WAL replay)")
if "pg_ctl" not in drill or "pg_is_in_recovery" not in drill:
    fail("restore drill does not start the restored server and wait for WAL replay")
if "RTO_DEADLINE_SECONDS" not in drill or "RTO measured" not in drill or "1800" not in drill:
    fail("restore drill does not measure RTO against the deadline")
if "rm -rf \"$GARAGE_RESTORE_DIR\"" not in drill:
    fail("restore drill cleanup does not remove GARAGE_RESTORE_DIR")
if "require_drill_env" not in drill or "WALG_S3_PREFIX" not in drill or "RESTORE_DRILL_TARGET_TIME" not in drill or "GARAGE_RPC_SECRET_FILE" not in drill:
    fail("restore drill preflight does not check its required environment")

timer = read("backup/cms-restore-drill.timer")
service = read("backup/cms-restore-drill.service")
if "OnCalendar=weekly" not in timer or "cms-restore-drill.service" not in timer:
    fail("restore drill has no weekly timer schedule")
if "restore-drill.sh" not in service:
    fail("restore drill service does not invoke restore-drill.sh")
note("WAL-G PGP public-key time-based PITR, restic Garage data+meta offsite backup, offline prune, markers, and real PITR drill wired")

# ── fresh-install bootstrap: roles.sql + six migration sets ─────────────────────────────────────
bootstrap_svc = services["db-bootstrap"]
bootstrap_entry = " ".join(str(part) for part in (bootstrap_svc.get("entrypoint") or []))
if "bootstrap.sh" not in bootstrap_entry:
    fail("db-bootstrap service is missing; fresh install never applies roles.sql and migrations")
bootstrap_mounts = {
    volume.get("target"): volume.get("source", "")
    for volume in (bootstrap_svc.get("volumes") or [])
    if isinstance(volume, dict)
}
if "/bootstrap/roles.sql" not in bootstrap_mounts or "/migrations" not in bootstrap_mounts:
    fail("db-bootstrap does not mount roles.sql and the service migrations")
bootstrap_script = read("postgres/bootstrap.sh")
if "roles.sql" not in bootstrap_script or "psql" not in bootstrap_script:
    fail("bootstrap script does not apply deploy/postgres/roles.sql")
for db in contract.get("restore_drill", {}).get("logical_databases", []):
    if db not in bootstrap_script:
        fail(f"bootstrap script does not apply the six service migration sets (missing {db})")
if "apply_migrations" not in bootstrap_script or "ROLE_PASSWORD_DIR" not in bootstrap_script:
    fail("bootstrap script does not apply the six service migration sets")
note("fresh install is wired: db-bootstrap applies roles.sql and the six service migration sets")

# ── shared WAL-G install routine (deduplicated) ──────────────────────────────────────────────────
postgres_df = read("postgres/Dockerfile")
backup_df = read("backup/Dockerfile")
if "install-walg.sh" not in postgres_df or "install-walg.sh" not in backup_df:
    fail("postgres and backup Dockerfiles do not share the pinned WAL-G install routine")
if postgres_df.count("github.com/wal-g") + backup_df.count("github.com/wal-g") > 0:
    fail("postgres and backup Dockerfiles duplicate the WAL-G download block")
walg_install = read("walg/install-walg.sh")
if "WALG_VERSION" not in walg_install or "sha256sum -c" not in walg_install:
    fail("the shared WAL-G install routine does not verify the pinned checksum")
note("WAL-G install routine is shared and checksum-verified")

# ── honest service buildability: only real CMake executable targets are claimed ────────────────
targets_manifest = json.loads(read("services/targets.json")).get("services", {})
if sorted(targets_manifest.keys()) != sorted(app_services):
    fail("services/targets.json does not declare all eight services")
services_df = read("services/Dockerfile")
for svc in app_services:
    entry = targets_manifest.get(svc, {})
    if entry.get("buildable"):
        target = entry.get("target", "")
        binary = entry.get("binary", "")
        if f"target={target}" not in services_df or f"bin={binary}" not in services_df:
            fail(f"services/Dockerfile does not build the real target {target} for {svc}")
    else:
        if svc not in services_df or "no executable CMake target yet" not in services_df:
            fail(f"services/Dockerfile claims to build {svc} although no executable target exists")
note("service image buildability matches real CMake targets; library-only services fail loudly as a documented gap")

# ── restic custody contract must match the mounted secret (no two-sided claim) ──────────────────
garage_contract = contract.get("garage", {})
if garage_contract.get("repository_password_location") != "backup-host-secret-file":
    fail("backup contract restic password custody does not match the backup-host secret mount")
if garage_contract.get("offsite_credentials") != "append-only":
    fail("backup contract does not require append-only offsite credentials")
if garage_contract.get("prune_location") != "offline-maintenance-host":
    fail("backup contract does not place restic prune on the offline maintenance host")
note("restic custody contract is honest: backup-host secret + append-only offsite credentials + offline prune")

# ── bootstrap SQL contract: stdin \set + \i roles.sql, migrate:up only, ledger ────────────────
if 'psql -X -v ON_ERROR_STOP=1 -d postgres -f "$ROLES_SQL"' in bootstrap_script:
    fail("bootstrap script pipes -f roles.sql while reading stdin")
if '\\set %s_password' not in bootstrap_script or '\\i %s' not in bootstrap_script:
    fail("bootstrap script does not pass roles.sql variables via stdin \\set and \\i")
if "migrate:up" not in bootstrap_script or "migrate:down" not in bootstrap_script:
    fail("bootstrap script does not apply only the migrate:up section")
if "schema_migrations" not in bootstrap_script:
    fail("bootstrap script has no migration ledger/idempotency")
if "partial role set" not in bootstrap_script or "to_regrole('cms_${role}')" not in bootstrap_script:
    fail("bootstrap script does not check all roles before applying roles.sql")
note("bootstrap SQL contract: stdin \\set + \\i roles.sql, migrate:up only, schema_migrations ledger")

# ── backup failure path and restore drill hardening ─────────────────────────────────────────────
if 'if ! bash "${HERE}/restic-garage.sh"' not in run_sh:
    fail("backup run continues after a failed Garage snapshot")
if 'bash "${HERE}/wal-g-basebackup.sh"' not in run_sh or "FAILED: WAL-G base backup" not in run_sh:
    fail("backup run continues after a failed WAL-G base backup")
drill_service = read("backup/cms-restore-drill.service")
if "User=cms-drill" not in drill_service or "EnvironmentFile=" not in drill_service:
    fail("restore drill service does not run as an unprivileged user with EnvironmentFile")
if "RESTORE_DRILL_UNLOCKED=1" in code_only(drill_service):
    fail("restore drill service hardcodes RESTORE_DRILL_UNLOCKED=1")
if "id -u" not in drill or "unprivileged user" not in drill:
    fail("restore drill does not refuse root")
if "trap cleanup EXIT" not in drill or "pg_ctl -D \"$PGDATA\" -m fast stop" not in drill:
    fail("restore drill does not clean up the scratch server/directory")
if "RESTORE_DRILL_SCRATCH_ROOT" not in drill or "refusing a non-empty PGDATA" not in drill:
    fail("restore drill does not refuse a non-empty or unsafe PGDATA")
for tool in ("wal-g", "restic", "psql", "pg_ctl"):
    if tool not in drill.split("require_tools", 1)[-1][:200] and tool not in drill:
        fail("restore drill preflight does not require wal-g/restic/psql/pg_ctl")
if "require_tools" not in drill or "for tool in wal-g restic psql pg_ctl" not in drill:
    fail("restore drill preflight does not require wal-g/restic/psql/pg_ctl")
if "BEGIN PGP PRIVATE KEY BLOCK" not in drill:
    fail("restore drill does not validate the offline key content")
if "s3 cp" not in drill or "--check-manifest" not in drill or "fetch_object_sha256" not in drill:
    fail("restore drill does not verify Garage hashes via S3 manifest")
note("backup failure path, unprivileged cleanup-safe restore drill, and S3 manifest hash check wired")

# ── Wave 7 gRPC services: assertion issuer, endpoints, key material and role secrets ────────────
for name in ("auth", "control", "bank", "classroom", "submission", "gateway"):
    env = services[name].get("environment") or {}
    if env.get("CMS_ASSERTION_ISSUER") != "cms-auth":
        fail(f"{name} does not set CMS_ASSERTION_ISSUER=cms-auth")

endpoint_expectations = {
    "control": {"CMS_AUTH_ENDPOINT": "https://auth:8443"},
    "bank": {"CMS_AUTH_ENDPOINT": "https://auth:8443"},
    "classroom": {
        "CMS_AUTH_ENDPOINT": "https://auth:8443",
        "CMS_SUBMISSION_ENDPOINT": "https://submission:8443",
    },
    "submission": {
        "CMS_AUTH_ENDPOINT": "https://auth:8443",
        "CMS_BANK_ENDPOINT": "https://bank:8443",
        "CMS_CLASSROOM_ENDPOINT": "https://classroom:8443",
    },
    "gateway": {
        "CMS_GATEWAY_AUTH_ENDPOINT": "https://auth:8443",
        "CMS_GATEWAY_BANK_ENDPOINT": "https://bank:8443",
        "CMS_GATEWAY_CLASSROOM_ENDPOINT": "https://classroom:8443",
        "CMS_GATEWAY_SUBMISSION_ENDPOINT": "https://submission:8443",
        "CMS_GATEWAY_ADMIN_ENDPOINT": "https://control:8443",
    },
    "generator": {
        "CMS_AUTH_ENDPOINT": "https://auth:8443",
        "CMSLEARN_BANK_ENDPOINT": "https://bank:8443",
        "CMSLEARN_CONTROL_ENDPOINT": "https://control:8443",
    },
}
for name, expected in endpoint_expectations.items():
    env = services[name].get("environment") or {}
    for variable, value in expected.items():
        if env.get(variable) != value:
            fail(f"{name} does not set {variable} to {value}")

ENDPOINT_SHAPE = re.compile(r"^https://(gateway|auth|control|bank|classroom|submission|judge|generator):8443$")
for name in app_services:
    env = services[name].get("environment") or {}
    for variable, value in env.items():
        if not variable.endswith("_ENDPOINT") or variable in ("OTEL_EXPORTER_OTLP_ENDPOINT", "CMS_S3_ENDPOINT", "CMSLEARN_S3_ENDPOINT"):
            continue
        if not ENDPOINT_SHAPE.fullmatch(str(value)):
            fail(f"{name} sets {variable} to {value}; every endpoint must be https://<service>:8443")

auth_env = services["auth"].get("environment") or {}
if auth_env.get("CMS_AUTH_SIGNING_KID") != "cms-auth-k1":
    fail("auth does not set CMS_AUTH_SIGNING_KID to the configured signing kid")
if not str(auth_env.get("CMS_AUTH_WEBAUTHN_ORIGIN", "")).startswith("https://"):
    fail("auth does not set CMS_AUTH_WEBAUTHN_ORIGIN to an https origin")
if auth_env.get("CMS_AUTH_DB_MAX_CONNECTIONS") != "20":
    fail("auth does not set CMS_AUTH_DB_MAX_CONNECTIONS=20")
if auth_env.get("CMS_SEAL_MASTER_KEY_FILE") != "/run/secrets/seal_master_key":
    fail("auth does not mount the seal master key at /run/secrets/seal_master_key")
if auth_env.get("CMS_SEAL_MASTER_KEY_ID") != "seal-mk-1":
    fail("auth does not set CMS_SEAL_MASTER_KEY_ID")

control_env = services["control"].get("environment") or {}
if control_env.get("CMS_SEAL_MASTER_KEY_FILE") != "/run/secrets/seal_master_key":
    fail("control does not mount the seal master key at /run/secrets/seal_master_key")
if control_env.get("CMS_SEAL_MASTER_KEY_ID") != "seal-mk-1":
    fail("control does not set CMS_SEAL_MASTER_KEY_ID")
if control_env.get("CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE") != "/run/secrets/audit_checkpoint_signing_key":
    fail("control does not mount the audit checkpoint signing key at /run/secrets/audit_checkpoint_signing_key")
if control_env.get("CMS_AUDIT_CHECKPOINT_SIGNING_KEY_ID") != "audit-cp-k1":
    fail("control does not set CMS_AUDIT_CHECKPOINT_SIGNING_KEY_ID")
if control_env.get("CMS_CONTROL_AUDIT_DATABASE_URL") != "postgres://cms_control_audit_writer@database:5432/cms_control":
    fail("control does not set CMS_CONTROL_AUDIT_DATABASE_URL to the audit writer role")


def secret_sources(name):
    return {item.get("source") for item in (services[name].get("secrets") or []) if isinstance(item, dict)}


for name in ("auth", "control"):
    if "seal_master_key" not in secret_sources(name):
        fail(f"{name} does not mount the seal_master_key secret")
if "audit_checkpoint_signing_key" not in secret_sources("control"):
    fail("control does not mount the audit_checkpoint_signing_key secret")
compose_raw = read("docker-compose.yml")
if "seal_master_key: { file: ./secrets/seal_master_key }" not in compose_raw:
    fail("docker-compose.yml does not declare seal_master_key from ./secrets/seal_master_key")
if "audit_checkpoint_signing_key: { file: ./secrets/audit_checkpoint_signing_key }" not in compose_raw:
    fail("docker-compose.yml does not declare audit_checkpoint_signing_key from ./secrets/audit_checkpoint_signing_key")
if "secrets/" not in read(".gitignore"):
    fail("deploy/.gitignore does not exclude secrets/")

submission_env = services["submission"].get("environment") or {}
for variable in ("CMS_NATS_URL", "CMS_S3_ENDPOINT", "CMS_S3_BUCKET", "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY"):
    if not str(submission_env.get(variable, "")).strip():
        fail(f"submission does not set {variable}")
if submission_env.get("CMS_S3_BUCKET") != "submissions":
    fail("submission does not set CMS_S3_BUCKET to submissions")

if "AUTH_DB_MAX_CONNECTIONS=20" not in read(".env.example"):
    fail("deploy/.env.example does not set AUTH_DB_MAX_CONNECTIONS=20")
gateway_env = services["gateway"].get("environment") or {}
if gateway_env.get("CMS_GATEWAY_IO_THREADS") != "2":
    fail("gateway does not set CMS_GATEWAY_IO_THREADS=2")
if gateway_env.get("CMS_GATEWAY_WORKERS") != "8":
    fail("gateway does not set CMS_GATEWAY_WORKERS=8")

readme = read("README.md")
if "control.pgpass carries both cms_control_app and cms_control_audit_writer lines" not in readme:
    fail("README.md does not document the control.pgpass audit-writer line")
note("Wave 7 services declare assertion issuer, per-service endpoints, seal/checkpoint key material, audit-writer DSN and S3/NATS inputs")

# ── Wave 17 shared env contract, judge NATS production mode, and generator runtime ───────────────
shared_env = {
    "OTEL_EXPORTER_OTLP_ENDPOINT": "http://otel-collector:4317",
    "CMS_MTLS_CERT_FILE": "/var/lib/cms-learn/tls/tls.crt",
    "CMS_MTLS_KEY_FILE": "/var/lib/cms-learn/tls/tls.key",
    "CMS_MTLS_CA_FILE": "/var/lib/cms-learn/tls/ca.crt",
    "CMS_ASSERTION_ISSUER": "cms-auth",
    "CMS_NATS_URL": "nats://nats:4222",
    "CMS_VALKEY_URL": "redis://valkey:6379",
}
for name in ("auth", "control", "bank", "classroom", "submission", "gateway", "judge", "generator"):
    env = services[name].get("environment") or {}
    for variable, value in shared_env.items():
        if env.get(variable) != value:
            fail(f"{name} does not set {variable}={value}")


def raw_service(name):
    match = re.search(rf"^  {re.escape(name)}:\n(.*?)(?=^  [a-z0-9-]+:\n|^volumes:\n|\Z)", compose_raw, re.M | re.S)
    return match.group(1) if match else ""


for name in ("submission", "judge"):
    if not re.search(r"^      CMS_NATS_URL: nats://nats:4222$", raw_service(name), re.M):
        fail(f"{name} does not set CMS_NATS_URL explicitly in its own environment block")
if not re.search(r"^      CMSLEARN_NATS_URL: nats://nats:4222$", raw_service("generator"), re.M):
    fail("generator does not set CMSLEARN_NATS_URL explicitly in its own environment block")

judge_command = judge.get("command") or []
if isinstance(judge_command, str):
    judge_command = judge_command.split()
if [str(part) for part in judge_command] != ["--mode", "nats"]:
    fail("judge does not run in NATS production mode (command --mode nats)")
judge_env = judge.get("environment") or {}
judge_required = {
    "CMS_SERVICE": "judge",
    "CMS_MTLS_IDENTITY": "cms-judge",
    "CMS_NATS_URL": "nats://nats:4222",
    "CMS_S3_ENDPOINT": "http://garage:3900",
    "CMS_S3_REGION": "us-east-1",
    "CMS_JUDGE_NSJAIL_CONFIG": "/etc/cms-learn/nsjail",
    "CMS_JUDGE_NSJAIL_PATH": "/usr/sbin/nsjail",
    "CMS_JUDGE_CGROUP_ROOT": "/sys/fs/cgroup",
    "CMS_JUDGE_SCRATCH_ROOT": "/var/lib/cms-learn/work",
    "CMS_JUDGE_ACK_WAIT_MS": "180000",
    "CMS_JUDGE_READY_FILE": "/run/cmslearn/judge-ready",
}
for variable, value in judge_required.items():
    if str(judge_env.get(variable, "")) != value:
        fail(f"judge does not set {variable}={value}")
for variable in ("AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY"):
    if not str(judge_env.get(variable, "")).strip():
        fail(f"judge does not set {variable}")
judge_mounts = {
    volume.get("target"): volume
    for volume in (judge.get("volumes") or [])
    if isinstance(volume, dict)
}
for target in ("/sys/fs/cgroup", "/var/lib/cms-learn/work", "/etc/cms-learn/nsjail"):
    if target not in judge_mounts:
        fail(f"judge does not mount {target}")
if judge_mounts["/sys/fs/cgroup"].get("read_only") is True:
    fail("judge mounts /sys/fs/cgroup read-only; nsjail must create cgroups")
if judge_mounts["/etc/cms-learn/nsjail"].get("read_only") is not True:
    fail("judge does not mount the nsjail manifest read-only")
judge_tmpfs = dict(tmpfs_entries(judge))
if "/var/lib/isolate" in judge_tmpfs or "/run/isolate" in judge_tmpfs:
    fail("judge still mounts the retired isolate tmpfs paths")
if "/tmp" not in judge_tmpfs:
    fail("judge has no writable /tmp tmpfs for nsjail")
judge_health = " ".join(str(part) for part in ((judge.get("healthcheck") or {}).get("test") or []))
if "test -f" not in judge_health or "/run/cmslearn/judge-ready" not in judge_health:
    fail("judge healthcheck does not probe the ready marker /run/cmslearn/judge-ready")

generator = services["generator"]
generator_env = generator.get("environment") or {}
generator_required = {
    "CMS_SERVICE": "generator",
    "CMS_MTLS_IDENTITY": "cms-generator",
    "PGPASSFILE": "/run/cmslearn/db.pgpass",
    "CMS_GENERATOR_DB_MAX_CONNECTIONS": "8",
    "CMSLEARN_S3_ENDPOINT": "http://garage:3900",
    "CMSLEARN_S3_REGION": "us-east-1",
    "CMSLEARN_S3_BUCKET": "cms-learn",
    "CMSLEARN_CONTENT_ROOT": "/usr/local/share/cms-learn/content",
    "CMSLEARN_GENERATOR_WORKER": "/usr/local/bin/cms_generate",
    "CMSLEARN_GENERATOR_MAX_CONCURRENT_JOBS": "2",
    "CMSLEARN_GENERATOR_MAX_CONCURRENT_PER_ORG": "1",
    "CMSLEARN_GENERATOR_MAX_LLM_CALLS_PER_ORG": "100",
    "CMSLEARN_NATS_URL": "nats://nats:4222",
    "CMS_NATS_URL": "nats://nats:4222",
    "CMSLEARN_NSJAIL_PATH": "/usr/sbin/nsjail",
    "CMSLEARN_GENERATOR_READY_FILE": "/run/cmslearn/generator-ready",
}
for variable, value in generator_required.items():
    if str(generator_env.get(variable, "")) != value:
        fail(f"generator does not set {variable}={value}")
for variable in ("CMSLEARN_COMMIT", "CMSLEARN_SEAL_KEY", "CMSLEARN_S3_ACCESS_KEY_ID", "CMSLEARN_S3_SECRET_ACCESS_KEY"):
    if not str(generator_env.get(variable, "")).strip():
        fail(f"generator does not set {variable}")
if generator_env.get("CMSLEARN_DATABASE_URL") != generator_env.get("DATABASE_URL"):
    fail("generator CMSLEARN_DATABASE_URL does not equal DATABASE_URL")
if not str(generator_env.get("DATABASE_URL", "")).endswith("/cms_generator"):
    fail("generator DATABASE_URL does not name cms_generator")
generator_tmpfs = dict(tmpfs_entries(generator))
if "/tmp" not in generator_tmpfs:
    fail("generator has no writable /tmp tmpfs for the worker sandbox")
generator_health = " ".join(str(part) for part in ((generator.get("healthcheck") or {}).get("test") or []))
if "test -f" not in generator_health or "/run/cmslearn/generator-ready" not in generator_health:
    fail("generator healthcheck does not probe the ready marker /run/cmslearn/generator-ready")
if "/dev/tcp/" in generator_health:
    fail("generator healthcheck still probes TCP 8443")
generator_deps = generator.get("depends_on") or {}
for target in ("database", "nats", "garage", "auth", "bank", "control", "step-ca-issuer"):
    if (generator_deps.get(target) or {}).get("condition") != "service_healthy":
        fail(f"generator does not depend on {target} healthy")

submission_deps = services["submission"].get("depends_on") or {}
if (submission_deps.get("garage") or {}).get("condition") != "service_healthy":
    fail("submission does not depend on garage healthy")
for name in ("control", "bank", "classroom", "submission", "generator"):
    deps = services[name].get("depends_on") or {}
    if (deps.get("auth") or {}).get("condition") != "service_healthy":
        fail(f"{name} does not depend on auth healthy")

for name in ("auth", "control", "bank", "classroom", "submission", "generator"):
    env = services[name].get("environment") or {}
    url = str(env.get("DATABASE_URL", ""))
    if not re.fullmatch(r"postgres://cms_[a-z_]+@database:5432/cms_[a-z_]+", url):
        fail(f"{name} DATABASE_URL is not postgres://<role>@database:5432/<database> without an embedded password")
    if env.get("PGPASSFILE") != "/run/cmslearn/db.pgpass":
        fail(f"{name} does not set PGPASSFILE=/run/cmslearn/db.pgpass")
    secrets_targets = {item.get("target") for item in (services[name].get("secrets") or []) if isinstance(item, dict)}
    if "db_password" not in secrets_targets:
        fail(f"{name} does not mount its db_password secret")

env_example = read(".env.example")
for line in (
    "GENERATOR_COMMIT=local",
    "GENERATOR_SEAL_KEY=",
    "GENERATOR_MAX_CONCURRENT_JOBS=2",
    "GENERATOR_MAX_CONCURRENT_PER_ORG=1",
    "GENERATOR_MAX_LLM_CALLS_PER_ORG=100",
    "GENERATOR_DB_MAX_CONNECTIONS=8",
):
    if not any(entry.strip() == line for entry in env_example.splitlines()):
        fail(f"deploy/.env.example does not declare {line.split('=')[0]}")

readme_text = read("README.md")
if "`GENERATOR_COMMIT` and `GENERATOR_SEAL_KEY`" not in readme_text:
    fail("README.md does not document the generator .env keys (GENERATOR_COMMIT and GENERATOR_SEAL_KEY)")
if "CMSLEARN_GENERATOR_READY_FILE=/run/cmslearn/generator-ready" not in readme_text:
    fail("README.md does not document the generator ready marker")
if "CMS_JUDGE_READY_FILE=/run/cmslearn/judge-ready" not in readme_text:
    fail("README.md does not document the judge ready marker")
if "https://<service>:8443" not in readme_text:
    fail("README.md does not document the canonical endpoint format https://<service>:8443")
note("Wave 17 env contract, judge NATS mode/ready marker, and generator runtime env/health/depends verified")
PY

# ── 4. restore-drill preflight proves the operator gates bite ───────────────────────────────────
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
grep -q 'WALG_S3_PREFIX is required' <<<"$out" || fail "restore drill preflight refusal does not name WALG_S3_PREFIX"

preflight RESTORE_DRILL_ISOLATED_HOST=1 RESTORE_DRILL_UNLOCKED=1 \
  RESTORE_DRILL_OFFLINE_KEY_FILE="$key_file" RESTIC_PASSWORD_FILE="$restic_password" \
  WALG_S3_PREFIX="s3://offsite.example.com/gate/wal-g" RESTORE_DRILL_TARGET_TIME="latest" \
  GARAGE_RPC_SECRET_FILE="$garage_rpc" GARAGE_ADMIN_TOKEN_FILE="$garage_admin" \
  PGDATA="$work/restore-drill/pgdata" RESTORE_DRILL_SCRATCH_ROOT="$work/restore-drill" \
  DEPLOYMENT_ENV=staging PATH="$work/bin:$PATH"
[ "$rc" -eq 0 ] || fail "restore drill preflight failed with the gates satisfied: $out"
note "restore drill refuses without the isolated host, operator-unlocked key, and drill environment"

# ── 5. offline restic prune refuses to run on the production host ───────────────────────────────
set +e
prune_out="$(env -u OFFLINE_MAINTENANCE -u RESTORE_DRILL_ISOLATED_HOST -u RESTIC_ADMIN_REPOSITORY \
  DEPLOYMENT_ENV=production bash "$deploy/backup/restic-prune.sh" 2>&1)"
prune_rc=$?
set -e
[ "$prune_rc" -ne 0 ] || fail "offline restic prune accepted a production run"
grep -q 'restic-prune refused' <<<"$prune_out" || fail "offline restic prune refusal does not name restic-prune"
note "offline restic prune refuses production"

# ── 6. backup health marker must fail on stale/failed backups ──────────────────────────────────
bash -c 'exec -a /usr/local/bin/run.sh sleep 60' &
stub_pid=$!
cleanup_work() { kill "$stub_pid" 2>/dev/null || true; if [ -d "$work/certs" ]; then docker run --rm -v "$work:/work" busybox:1.37.0@sha256:5b0da975d434fb4475a57a353c505122dffbe8b066b7414a3a4391e20bc41028 sh -c 'rm -rf /work/certs' >/dev/null 2>&1 || true; fi; rm -rf "$work"; }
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

# ── 7. backup failure path marks health red ────────────────────────────────────────────────────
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

# ── 8. bootstrap applies stdin \\set + \\i roles.sql and only migrate:up, via stub psql ──────────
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
psql_bin="$work/bin/psql"
cat > "$psql_bin" <<'STUB'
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
chmod +x "$psql_bin"
export PSQL_ARGS_LOG="$work/psql-args.log"
export PSQL_STDIN_LOG="$work/psql-stdin.log"
: > "$PSQL_ARGS_LOG"; : > "$PSQL_STDIN_LOG"
PATH="$work/bin:$PATH" PGHOST=gate PGPORT=5432 PGUSER=postgres PGPASSFILE=/dev/null \
  ROLES_SQL="$deploy/postgres/roles.sql" MIGRATIONS_ROOT="$mig_root" ROLE_PASSWORD_DIR="$roles_dir" \
  bash "$deploy/postgres/bootstrap.sh" >"$work/bootstrap.out" 2>&1 \
  || fail "bootstrap script failed against stub psql: $(tail -3 "$work/bootstrap.out" | tr '\n' ' ')"
grep -Fq "\\set auth_migrator_password 'gate-auth_migrator-secret'" "$PSQL_STDIN_LOG" \
  || fail "bootstrap does not pass role passwords via stdin \\set"
grep -Fq "\\i $deploy/postgres/roles.sql" "$PSQL_STDIN_LOG" \
  || fail "bootstrap does not \\i roles.sql from stdin"
if grep -q 'gate-auth_migrator-secret' "$PSQL_ARGS_LOG"; then
  fail "bootstrap leaks a role password in psql argv"
fi
if grep -q 'DROP TABLE keep_me_' "$PSQL_STDIN_LOG"; then
  fail "bootstrap applies the migrate:down section"
fi
for svc in auth control bank classroom submission generator; do
  grep -q "CREATE TABLE keep_me_${svc}" "$PSQL_STDIN_LOG" \
    || fail "bootstrap does not apply the migrate:up section for ${svc}"
  grep -q "schema_migrations (version) VALUES ('0001_init')" "$PSQL_STDIN_LOG" \
    || fail "bootstrap does not record ${svc} migrations in the ledger"
done
note "bootstrap applies roles.sql via stdin and only migrate:up with a ledger"

# ── 9. per-service certificate issuance smoke test (root container + chown to uid 10001) ───────
cat > "$work/bin/step" <<'STUB'
#!/bin/sh
if [ "$1" = "ca" ] && [ "$2" = "health" ]; then exit 0; fi
if [ "$1" = "ca" ] && [ "$2" = "certificate" ]; then
  printf '%s\n' "$*" >> /work/step.log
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
cat > "$work/issue-smoke.sh" <<'STUB'
#!/bin/sh
set -eu
export PATH=/work/bin:$PATH
export STEP_LOG=/work/step.log
export ISSUE_ONCE=1
export CERT_ROOT=/work/certs
export STEP_CA_ROOT=/work/root_ca.crt
export PROVISIONER_PASSWORD_FILE=/work/prov.password
export SERVICE_UID=10001 SERVICE_GID=10001
sh /deploy/step-ca/issue-certs.sh > /work/issue.out 2>&1
STUB
chmod +x "$work/issue-smoke.sh"
busybox_image="busybox:1.37.0@sha256:5b0da975d434fb4475a57a353c505122dffbe8b066b7414a3a4391e20bc41028"
docker run --rm --user 0:0 -v "$work:/work" -v "$deploy:/deploy:ro" "$busybox_image" sh /work/issue-smoke.sh \
  || fail "certificate issuance smoke failed inside the container: $(tail -3 "$work/issue.out" 2>/dev/null | tr '\n' ' ')"
for svc in gateway auth control bank classroom submission judge generator; do
  [ -s "$work/certs/$svc/tls.crt" ] && [ -s "$work/certs/$svc/tls.key" ] && [ -s "$work/certs/$svc/ca.crt" ] \
    || fail "certificate issuance did not produce leaf files for ${svc}"
  grep -q "cms-${svc} .*--not-after 24h" "$work/step.log" \
    || fail "certificate issuance did not request a 24h leaf for cms-${svc}"
  if [ "$(stat -c '%u:%g' "$work/certs/$svc/tls.key")" != "10001:10001" ]; then
    fail "certificate issuance did not chown tls.key to 10001:10001 for ${svc}"
  fi
done
docker run --rm --user 10001:10001 -v "$work/certs:/certs:ro" "$busybox_image" sh -c 'test -r /certs/gateway/tls.key' \
  || fail "certificate issuance tls.key is not readable by the service uid 10001"
docker run --rm -v "$work:/work" "$busybox_image" sh -c 'rm -rf /work/certs' >/dev/null 2>&1 || true
note "certificate issuance smoke test produced 8 distinct 24h identities owned by uid 10001"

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
