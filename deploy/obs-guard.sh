#!/bin/sh
# Fail-loud guard for the mutually exclusive observability profiles (ADR 0084, ADR 0092).
#
# Invocation: COMPOSE_PROFILES=... DEPLOYMENT_ENV=production sh deploy/obs-guard.sh
# Allowed: exactly one of obs-lean or obs-apm (the bootstrap token is ignored).
# Empty (or bootstrap-only) is allowed only outside production.
# Rejected: both profiles, an unknown profile entry, or empty in production.

set -eu

PROFILES="${COMPOSE_PROFILES:-}"
ENV_NAME="${DEPLOYMENT_ENV:-production}"

fail() {
  printf 'obs-guard: %s\n' "$1" >&2
  exit 1
}

entries="$(printf '%s' "$PROFILES" | tr ',' ' ' | tr -s '[:space:]' '\n' | sed '/^$/d')"

has_lean=0
has_apm=0
unknown=""

for entry in $entries; do
  case "$entry" in
    obs-lean) has_lean=1 ;;
    obs-apm) has_apm=1 ;;
    bootstrap) ;;
    *) unknown="${unknown}${unknown:+, }${entry}" ;;
  esac
done

if [ "$has_lean" -eq 1 ] && [ "$has_apm" -eq 1 ]; then
  fail "both obs-lean and obs-apm are enabled; choose exactly one"
fi

if [ -n "$unknown" ]; then
  fail "unknown COMPOSE_PROFILES entry '${unknown}'; allowed profiles are obs-lean and obs-apm"
fi

if [ "$has_lean" -eq 0 ] && [ "$has_apm" -eq 0 ]; then
  if [ "$ENV_NAME" = "production" ]; then
    fail "COMPOSE_PROFILES is empty in production; set obs-lean or obs-apm"
  fi
  printf 'obs-guard: no observability profile selected outside production\n'
  exit 0
fi

printf 'obs-guard: observability profile enabled\n'
exit 0
