#!/usr/bin/env bash
# Shared helpers for the cms-learn operator CLI. Sourced by ./cms-learn.
set -euo pipefail

REPO_ROOT="${CMS_LEARN_REPO_ROOT:?CMS_LEARN_REPO_ROOT is not set}"
DEPLOY_DIR="${REPO_ROOT}/deploy"
RUNTIME_DIR="${DEPLOY_DIR}/.runtime"
SECRETS_DIR="${DEPLOY_DIR}/secrets"
ENV_FILE="${DEPLOY_DIR}/.env"

die() { printf 'cms-learn: %s\n' "$*" >&2; exit 1; }
warn() { printf 'cms-learn: warning: %s\n' "$*" >&2; }
info() { printf '%s\n' "$*"; }

ensure_runtime_dir() {
  mkdir -p "$RUNTIME_DIR"
  chmod 0755 "$RUNTIME_DIR"
}

env_value() {
  local key="$1"
  [ -f "$ENV_FILE" ] || return 0
  awk -v k="$key" 'index($0, k "=") == 1 { print substr($0, length(k) + 2); exit }' "$ENV_FILE"
}

env_set() {
  local key="$1" value="$2" temp
  [ -f "$ENV_FILE" ] || die "deploy/.env is missing; run ./cms-learn setup first"
  ensure_runtime_dir
  temp="$(mktemp "$RUNTIME_DIR/.env.XXXXXX")"
  awk -v k="$key" -v v="$value" '
    index($0, k "=") == 1 && !done { print k "=" v; done = 1; next }
    { print }
    END { if (!done) print k "=" v }
  ' "$ENV_FILE" > "$temp"
  chmod 0600 "$temp"
  mv -f "$temp" "$ENV_FILE"
}

profile_name() {
  local value
  value="$(env_value COMPOSE_PROFILES)"
  case "$value" in
    obs-apm) printf 'obs-apm\n' ;;
    obs-lean|"") printf 'obs-lean\n' ;;
    *) printf 'obs-lean\n' ;;
  esac
}

compose_files() {
  local files=(-f "$DEPLOY_DIR/docker-compose.yml")
  if [ "$(profile_name)" = "obs-apm" ]; then
    files+=(-f "$DEPLOY_DIR/docker-compose.apm.yml")
  fi
  if [ -f "$RUNTIME_DIR/compose.yml" ]; then
    files+=(-f "$RUNTIME_DIR/compose.yml")
  fi
  printf '%s\n' "${files[@]}"
}

compose() {
  local files=()
  while IFS= read -r file; do files+=("$file"); done < <(compose_files)
  docker compose "${files[@]}" --env-file "$ENV_FILE" --profile "$(profile_name)" "$@"
}

require_configured() {
  [ -f "$ENV_FILE" ] || die "deploy/.env is missing; run ./cms-learn setup first"
  [ -d "$SECRETS_DIR" ] || die "deploy/secrets is missing; run ./cms-learn setup first"
}

require_docker() {
  command -v docker >/dev/null 2>&1 || die "docker is not installed on PATH"
  docker info >/dev/null 2>&1 || die "the Docker daemon is not reachable"
}

port_listening() {
  local port="$1"
  command -v ss >/dev/null 2>&1 || return 1
  ss -H -ltn 2>/dev/null | awk -v suffix=":${port}" '$4 ~ (suffix "$") { found = 1 } END { exit found ? 0 : 1 }'
}

port_usable() {
  local port="$1"
  case "$port" in ''|*[!0-9]*) return 1 ;; esac
  [ "$port" -ge 1 ] && [ "$port" -le 65535 ] || return 1
  ! port_listening "$port"
}

find_free_port() {
  local candidate="${1:-18080}"
  while ! port_usable "$candidate"; do
    candidate=$((candidate + 1))
    [ "$candidate" -le 65000 ] || die "no free localhost port found"
  done
  printf '%s\n' "$candidate"
}

prompt_value() {
  local prompt="$1" default="${2:-}" answer
  while :; do
    if [ -n "$default" ]; then
      printf '%s [%s]: ' "$prompt" "$default" >&2
    else
      printf '%s: ' "$prompt" >&2
    fi
    if ! IFS= read -r answer; then
      if [ -n "$default" ]; then
        printf '%s' "$default"
        return 0
      fi
      printf '\n' >&2
      die "input ended while reading: $prompt"
    fi
    [ -n "$answer" ] || answer="$default"
    if [ -n "$answer" ]; then
      printf '%s' "$answer"
      return 0
    fi
    printf 'A value is required.\n' >&2
  done
}

prompt_secret() {
  local prompt="$1" value
  printf '%s' "$prompt" >&2
  IFS= read -rs value || value=""
  printf '\n' >&2
  [ -n "$value" ] || die "a value is required"
  printf '%s' "$value"
}

prompt_confirm() {
  local prompt="$1" default="${2:-y}" answer
  printf '%s [%s]: ' "$prompt" "$default" >&2
  IFS= read -r answer || answer="$default"
  [ -n "$answer" ] || answer="$default"
  case "$answer" in
    y|Y|yes|YES) return 0 ;;
    *) return 1 ;;
  esac
}

write_atomic() {
  local path="$1" content="$2" mode="${3:-0644}" temp
  ensure_runtime_dir
  temp="$(mktemp "$RUNTIME_DIR/.file.XXXXXX")"
  printf '%s' "$content" > "$temp"
  chmod "$mode" "$temp"
  mv -f "$temp" "$path"
}

stack_is_up() {
  [ -f "$ENV_FILE" ] || return 1
  command -v docker >/dev/null 2>&1 || return 1
  docker info >/dev/null 2>&1 || return 1
  [ -n "$(compose ps -q proxy 2>/dev/null || true)" ]
}
