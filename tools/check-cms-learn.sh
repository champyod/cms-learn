#!/usr/bin/env bash
# Operator CLI tests: setup secrets/modes, exposure/backup guards, port detection, fallbacks.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
fixture="$work/repo"
bin="$work/bin"
mkdir -p "$fixture/deploy" "$fixture/scripts" "$bin"
cp "$repo/cms-learn" "$fixture/cms-learn"
chmod +x "$fixture/cms-learn"
cp -R "$repo/scripts/cms-learn" "$fixture/scripts/cms-learn"
cp "$repo/deploy/.env.example" "$repo/deploy/Caddyfile" "$fixture/deploy/"

fail() { printf 'cms-learn tests FAILED: %s\n' "$*" >&2; exit 1; }
pass() { printf '  [ok]   %s\n' "$*"; }
contains() { printf '%s\n' "$1" | grep -Fq -- "$2"; }

cat > "$bin/ss" <<'SH'
#!/bin/sh
printf '%s\n' "${FAKE_SS:-}"
SH
cat > "$bin/docker" <<'SH'
#!/bin/sh
printf '%s\n' "$*" >> "${DOCKER_LOG:-/dev/null}"
case "$*" in
  *" ps -q auth"*) echo "auth-container"; exit 0 ;;
  *" ps -q proxy"*) [ "${FAKE_STACK_UP:-0}" = 1 ] && echo "proxy-container" || true; exit 0 ;;
  *"create-account"*)
    cat > "${PASSWORD_STDIN_LOG:-/dev/null}"
    echo "018f0000-0000-7000-8000-000000000099"; exit 0 ;;
  *"list-accounts"*)
    printf 'admin\tactive\tadmin@example.com\tAdmin User\t018f0000-0000-7000-8000-000000000099\n'; exit 0 ;;
  *" info"*|"info"*) exit 0 ;;
  *" ps -a "*) exit 0 ;;
esac
exit 0
SH
chmod +x "$bin/ss" "$bin/docker"
export PATH="$bin:$PATH"
export DOCKER_LOG="$work/docker.log"
export PASSWORD_STDIN_LOG="$work/password.stdin"

export FAKE_SS=""
out="$(cd "$fixture" && ./cms-learn setup --domain learn.example.com --email admin@example.com \
  --profile obs-lean --mode standalone --exposure private --defer-backup --no-start --no-user 2>&1)" \
  || fail "standalone setup failed: $out"
[ "$(stat -c %a "$fixture/deploy/.env")" = "600" ] || fail "deploy/.env is not 0600"
[ "$(stat -c %a "$fixture/deploy/secrets")" = "755" ] || fail "secrets directory is not 0755"
[ "$(stat -c %a "$fixture/deploy/secrets/roles/auth_app.password")" = "644" ] || fail "secret file is not 0644"
owner_pw="$(sed -n 's/^POSTGRES_PASSWORD=//p' "$fixture/deploy/.env")"
[ -n "$owner_pw" ] || fail "POSTGRES_PASSWORD was not generated"
if printf '%s\n' "$out" | grep -Fq -- "$owner_pw"; then fail "setup echoed a secret"; fi
contains "$(cat "$fixture/deploy/.env")" "COMPOSE_PROFILES=obs-lean" || fail "profile not written"
contains "$(cat "$fixture/deploy/.env")" "BACKUP_DEFERRED=1" || fail "deferred backup flag missing"
contains "$(cat "$fixture/deploy/.runtime/Caddyfile")" "@private_maintenance" || fail "private exposure handler missing"
contains "$(cat "$fixture/deploy/.runtime/compose.yml")" "./.runtime/Caddyfile" || fail "Caddyfile overlay missing"
contains "$(cat "$fixture/deploy/.runtime/compose.yml")" "CMS_GATEWAY_TRUSTED_PROXIES" || fail "gateway trust overlay missing"
contains "$(cat "$fixture/deploy/.runtime/Caddyfile")" "import sites.d/*.caddy" || fail "sites.d drop-in import missing"
pass "setup writes 0600 env, 0644/0755 secrets, private Caddy overlay and no secret echo"

set +e
out="$(cd "$fixture" && ./cms-learn exposure public 2>&1)"
rc=$?
set -e
[ "$rc" -ne 0 ] || fail "public exposure succeeded with deferred backups"
contains "$out" "./cms-learn backup setup" || fail "public guard does not direct to backup setup"
[ "$(cat "$fixture/deploy/.runtime/exposure")" = "private" ] || fail "exposure changed despite guard"
pass "public exposure refuses while backups are deferred"

cat > "$work/pgp.asc" <<'PGP'
-----BEGIN PGP PUBLIC KEY BLOCK-----

mQINBGexamplepublickeybase64line1
mQINBGexamplepublickeybase64line2
-----END PGP PUBLIC KEY BLOCK-----
PGP
printf 'https://s3.example.net\ns3:https://s3.example.net/cms-learn-garage\ns3://bucket-cms/wal-g\nACCESSKEY\nSECRETKEY\n%s\n' "$work/pgp.asc" \
  | (cd "$fixture" && ./cms-learn backup setup >/dev/null 2>&1) \
  || fail "backup setup failed"
contains "$(cat "$fixture/deploy/.env")" "BACKUP_DEFERRED=0" || fail "backup defer flag not cleared"
[ "$(stat -c %a "$fixture/deploy/secrets/walg_pg_public_key.asc")" = "644" ] || fail "PGP public key mode is not 0644"
(cd "$fixture" && ./cms-learn exposure public >/dev/null 2>&1) || fail "public exposure after backup setup failed"
if grep -q "@private_maintenance" "$fixture/deploy/.runtime/Caddyfile"; then fail "public Caddyfile still has maintenance"; fi
pass "backup setup enables public exposure and removes the maintenance handler"

export FAKE_SS="LISTEN 0 0 0.0.0.0:80 0.0.0.0:*
LISTEN 0 0 0.0.0.0:443 0.0.0.0:*"
out="$(cd "$fixture" && ./cms-learn setup --domain learn.example.com --email admin@example.com \
  --profile obs-lean --port 19090 --exposure private --defer-backup --no-start --no-user </dev/null 2>&1)" \
  || fail "reverse-proxy setup failed: $out"
contains "$out" "80=busy" || fail "port detection did not report busy 80"
contains "$out" "443=busy" || fail "port detection did not report busy 443"
[ "$(cat "$fixture/deploy/.runtime/proxy-mode")" = "reverse-proxy" ] || fail "busy 80 did not choose reverse-proxy mode"
contains "$(cat "$fixture/deploy/.runtime/compose.yml")" "127.0.0.1:19090:8080" || fail "reverse-proxy bind missing"
contains "$(cat "$fixture/deploy/.runtime/Caddyfile")" "http://{\$DOMAIN}" || fail "reverse-proxy Caddyfile site missing"
contains "$(cat "$fixture/deploy/.runtime/Caddyfile")" "http.request.header.X-Forwarded-For" || fail "reverse-proxy XFF handling missing"
contains "$(cat "$fixture/deploy/.runtime/Caddyfile")" "http.request.header.X-Forwarded-Proto" || fail "reverse-proxy XFP handling missing"
if grep -Fq "key {remote_host}" "$fixture/deploy/.runtime/Caddyfile"; then
  fail "reverse-proxy Caddyfile still rate-limits on remote_host"
fi
if grep -Eiq 'crowdsec|appsec' "$fixture/deploy/.runtime/Caddyfile"; then
  fail "reverse-proxy Caddyfile still contains duplicate CrowdSec/AppSec directives"
fi
contains "$out" "Host: learn.example.com" || fail "reverse-proxy header contract Host missing"
contains "$out" "X-Forwarded-For: client address" || fail "reverse-proxy header contract XFF missing"
contains "$out" "X-Forwarded-Proto: https" || fail "reverse-proxy header contract proto missing"
contains "$out" "X-Accel-Buffering: no" || fail "reverse-proxy header contract SSE buffering missing"
contains "$out" "proxy_buffering off" || fail "reverse-proxy header contract proxy buffering missing"
pass "port detection selects reverse-proxy mode and emits bind, Caddy overlay and header contract"

export FAKE_SS=""
out="$(cd "$fixture" && ./cms-learn setup --domain learn.example.com --email admin@example.com \
  --profile obs-lean --mode custom --http-port 19081 --https-port 19082 --exposure private \
  --defer-backup --no-start --no-user 2>&1)" || fail "custom ports setup failed: $out"
contains "$(cat "$fixture/deploy/.runtime/compose.yml")" "19081:8080" || fail "custom HTTP port missing"
contains "$(cat "$fixture/deploy/.runtime/compose.yml")" "19082:8443" || fail "custom HTTPS port missing"
pass "custom HTTP/HTTPS ports are written to the runtime overlay"

out="$(cd "$fixture" && printf 'q\n' | ./cms-learn 2>&1)"
contains "$out" "cms-learn operator console" || fail "non-TTY fallback menu did not print"
contains "$out" "Guided setup" || fail "fallback menu missing actions"
pass "non-TTY invocation falls back to the numbered Bash menu"

printf 'admin@example.com\nAdmin User\nadmin\nSuperSecret123!\n' \
  | (cd "$fixture" && ./cms-learn user add > "$work/user-add.out" 2>&1) \
  || fail "user add failed: $(cat "$work/user-add.out")"
password="$(cat "$work/password.stdin")"
[ "$password" = "SuperSecret123!" ] || fail "password did not reach the auth CLI stdin"
if grep -Fq -- "SuperSecret123!" "$DOCKER_LOG"; then fail "password leaked into Docker argv"; fi
if grep -Fq -- "SuperSecret123!" "$work/user-add.out"; then fail "password was echoed"; fi
contains "$(cat "$work/user-add.out")" "018f0000-0000-7000-8000-000000000099" || fail "created principal id missing"
out="$(cd "$fixture" && ./cms-learn user list 2>&1)"
contains "$out" "admin@example.com" || fail "user list did not show the account"
pass "user add pipes a hidden password without echo or argv and user list formats accounts"

out="$(cd "$fixture" && printf 'q\n' | ./cms-learn --no-tui 2>&1)"
contains "$out" "cms-learn operator console" || fail "--no-tui non-TTY menu did not print"
contains "$out" "Guided setup" || fail "--no-tui fallback menu missing actions"
pass "--no-tui forces the plain Bash fallback menu"

out="$(cd "$fixture" && UPSTREAM_TRUSTED_PROXIES=203.0.113.0/24 ./cms-learn setup \
  --domain learn.example.com --email admin@example.com --profile obs-lean --mode standalone \
  --exposure private --defer-backup --no-start --no-user 2>&1)" || fail "trusted-upstream setup failed: $out"
contains "$(cat "$fixture/deploy/.runtime/Caddyfile")" "trusted_proxies static 203.0.113.0/24" \
  || fail "UPSTREAM_TRUSTED_PROXIES was not written to the Caddyfile"
contains "$(cat "$fixture/deploy/.runtime/Caddyfile")" "header_up X-Forwarded-For {client_ip}" \
  || fail "trusted upstream did not switch XFF to client_ip"
contains "$(cat "$fixture/deploy/.runtime/Caddyfile")" "key {client_ip}" \
  || fail "trusted upstream did not rewrite rate_limit keys to client_ip"
if grep -Fq "key {remote_host}" "$fixture/deploy/.runtime/Caddyfile"; then
  fail "trusted upstream left a remote_host rate_limit key"
fi
contains "$(cat "$fixture/deploy/.env")" "UPSTREAM_TRUSTED_PROXIES=203.0.113.0/24" \
  || fail "UPSTREAM_TRUSTED_PROXIES was not persisted"
if grep -Fq "private_ranges" "$fixture/deploy/.runtime/Caddyfile"; then fail "trusted upstream used blind private ranges"; fi
pass "explicit upstream CIDR is persisted, trusted and switches XFF to client_ip"

printf 'cms-learn tests: OK\n'
