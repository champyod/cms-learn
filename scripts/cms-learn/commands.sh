#!/usr/bin/env bash
# Direct operator subcommands and the plain Bash fallback menu.

usage() {
  cat <<'USAGE'
Usage: ./cms-learn [command]

Commands:
  setup                     guided production setup
  start | stop | restart    control the stack
  status                    health table, exposure mode and backup warning
  exposure [public|private] switch exposure mode
  user add | user list      manage accounts through the running auth service
  backup [setup|status|run] configure, inspect or run offsite backups
  upgrade                   rebuild/pull, migrate and restart
  doctor                    pre-flight host checks
  logs [service]            show or follow container logs

With no arguments in a terminal, ./cms-learn opens the interactive menu.
Add --no-tui to force the native Bash menu and prompts.
USAGE
}

status_header() {
  if [ ! -f "$ENV_FILE" ]; then
    printf 'Not configured — run ./cms-learn setup first\n'
    return 0
  fi
  local domain backup
  domain="$(env_value DOMAIN)"
  if backup_is_configured; then backup="configured"; else backup="DEFERRED"; fi
  printf 'Domain: %s | Exposure: %s | Backups: %s | Mode: %s\n' \
    "${domain:-unset}" "$(exposure_mode)" "$backup" "$(proxy_mode)"
}

is_oneshot_service() {
  case "$1" in
    obs-guard|pki-init|db-bootstrap|stack-init-garage|stack-init-nats|crowdsec-init|signoz-schema-migrator)
      return 0 ;;
    *) return 1 ;;
  esac
}

cmd_status() {
  if [ ! -f "$ENV_FILE" ]; then
    printf 'cms-learn is not configured: run ./cms-learn setup\n'
    return 0
  fi
  local ps_out="" unhealthy=0 total=0 healthy=0 saw_proxy=false
  local service state health exit_code result
  printf 'cms-learn status\n'
  printf '  Deployment : %s\n' "$REPO_ROOT"
  printf '  Domain     : %s\n' "$(env_value DOMAIN)"
  printf '  Endpoint   : %s\n' "$(public_endpoint)"
  printf '  Exposure   : %s\n' "$(exposure_mode)"
  printf '  Networking : %s\n' "$(proxy_mode)"
  if backup_is_configured; then
    printf '  Backups    : configured\n'
  else
    printf '  Backups    : DEFERRED\n'
    printf '  WARNING    : offsite backups are deferred; run ./cms-learn backup setup before public exposure\n'
  fi
  printf '\n'
  if command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
    ps_out="$(compose --profile bootstrap ps -a --format '{{.Service}}\t{{.State}}\t{{.Health}}\t{{.ExitCode}}' 2>/dev/null || true)"
  fi
  if [ -z "$ps_out" ]; then
    printf 'Stack is stopped.\n'
    return 0
  fi
  printf '%-22s %-10s %-10s %s\n' SERVICE STATE HEALTH RESULT
  while IFS=$'\t' read -r service state health exit_code; do
    [ -n "$service" ] || continue
    total=$((total + 1))
    [ "$service" = "proxy" ] && saw_proxy=true
    result="healthy"
    if [ "$state" = "exited" ] && [ "${exit_code:-0}" = "0" ]; then
      result="exited 0"
      if ! is_oneshot_service "$service"; then result="unexpected exit 0"; unhealthy=$((unhealthy + 1)); else healthy=$((healthy + 1)); fi
    elif [ "$state" = "running" ] && { [ "$health" = "healthy" ] || [ -z "$health" ]; }; then
      result="healthy"
      healthy=$((healthy + 1))
    else
      if [ "$state" = "running" ] && [ -n "$health" ]; then result="$health"; else result="$state${exit_code:+ exit $exit_code}"; fi
      unhealthy=$((unhealthy + 1))
    fi
    printf '%-22s %-10s %-10s %s\n' "$service" "$state" "${health:--}" "$result"
  done < <(printf '%s\n' "$ps_out" | awk -F'\t' 'NF >= 4' | LC_ALL=C sort)
  if [ "$saw_proxy" = true ]; then
    local oneshot
    for oneshot in obs-guard pki-init db-bootstrap stack-init-garage stack-init-nats crowdsec-init; do
      if ! printf '%s\n' "$ps_out" | awk -F'\t' -v svc="$oneshot" '$1 == svc { found = 1 } END { exit found ? 0 : 1 }'; then
        printf '%-22s %-10s %-10s %s\n' "$oneshot" "missing" "-" "one-shot not found"
        unhealthy=$((unhealthy + 1))
      fi
    done
  fi
  printf '\n%d/%d entries healthy, %d unhealthy\n' "$healthy" "$total" "$unhealthy"
  [ "$unhealthy" -eq 0 ] || return 1
}

cmd_start() {
  require_configured
  require_docker
  [ -f "$RUNTIME_DIR/Caddyfile" ] && [ -f "$RUNTIME_DIR/compose.yml" ] || write_runtime_config
  compose --profile bootstrap build
  compose --profile bootstrap rm -sf db-bootstrap >/dev/null 2>&1 || true
  compose --profile bootstrap run --name db-bootstrap db-bootstrap
  compose up -d --wait --wait-timeout 900
  printf 'cms-learn stack started.\n'
}

cmd_stop() {
  require_configured
  require_docker
  compose --profile bootstrap rm -sf db-bootstrap >/dev/null 2>&1 || true
  compose down
  printf 'cms-learn stack stopped.\n'
}

cmd_restart() {
  cmd_stop
  cmd_start
}

cmd_upgrade() {
  require_configured
  require_docker
  compose config > "$DEPLOY_DIR/.previous-compose.yml"
  compose --profile bootstrap build
  compose pull --ignore-buildable
  compose --profile bootstrap rm -sf db-bootstrap >/dev/null 2>&1 || true
  compose --profile bootstrap run --name db-bootstrap db-bootstrap
  compose up -d --wait --wait-timeout 900
  printf 'Upgrade complete. Rollback: restore deploy/.previous-compose.yml and run ./cms-learn restart.\n'
}

doctor_line() { printf '  [%-4s] %s\n' "$1" "$2"; }

cmd_doctor() {
  local failures=0 profile required_ram required_disk
  profile="$(profile_name)"
  if [ "$profile" = "obs-apm" ]; then required_ram=24; required_disk=120; else required_ram=16; required_disk=80; fi
  printf 'cms-learn doctor\n'
  if command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
    doctor_line ok "Docker daemon reachable"
  else
    doctor_line FAIL "Docker daemon is not reachable"
    failures=$((failures + 1))
  fi
  local cgroup_type=""
  cgroup_type="$(stat -fc %T /sys/fs/cgroup 2>/dev/null || true)"
  if [ "$cgroup_type" = "cgroup2fs" ] || [ -f /sys/fs/cgroup/cgroup.controllers ]; then
    doctor_line ok "cgroup v2 present (${cgroup_type:-cgroup.controllers})"
  else
    doctor_line FAIL "cgroup v2 is not mounted at /sys/fs/cgroup"
    failures=$((failures + 1))
  fi
  if [ -d /sys/fs/cgroup/cms-judge ] && [ -r /sys/fs/cgroup/cms-judge/cgroup.controllers ]; then
    local controllers
    controllers="$(cat /sys/fs/cgroup/cms-judge/cgroup.controllers 2>/dev/null || true)"
    if printf '%s ' "$controllers" | grep -qw cpu && printf '%s ' "$controllers" | grep -qw memory && printf '%s ' "$controllers" | grep -qw pids; then
      doctor_line ok "delegated nsjail cgroup /sys/fs/cgroup/cms-judge has cpu, memory and pids"
    else
      doctor_line FAIL "delegated /sys/fs/cgroup/cms-judge lacks cpu, memory or pids (${controllers:-empty})"
      failures=$((failures + 1))
    fi
  else
    doctor_line FAIL "delegated nsjail cgroup /sys/fs/cgroup/cms-judge is missing"
    failures=$((failures + 1))
  fi
  local ram_gb disk_gb
  ram_gb="$(awk '/MemTotal/ { printf "%.1f", $2 / 1024 / 1024 }' /proc/meminfo 2>/dev/null || echo 0)"
  disk_gb="$(df -Pk / 2>/dev/null | awk 'NR == 2 { printf "%.1f", $4 / 1024 / 1024 }')"
  if awk -v have="$ram_gb" -v need="$required_ram" 'BEGIN { exit !(have >= need) }'; then
    doctor_line ok "RAM ${ram_gb} GB (>= ${required_ram} GB recommended for ${profile})"
  else
    doctor_line warn "RAM ${ram_gb} GB (below ${required_ram} GB recommended for ${profile})"
  fi
  if awk -v have="$disk_gb" -v need="$required_disk" 'BEGIN { exit !(have >= need) }'; then
    doctor_line ok "disk ${disk_gb} GB free (>= ${required_disk} GB recommended for ${profile})"
  else
    doctor_line warn "disk ${disk_gb} GB free (below ${required_disk} GB recommended for ${profile})"
  fi
  local mode port
  local ports=()
  mode="$(proxy_mode)"
  local proxy_up=false
  stack_is_up && proxy_up=true
  case "$mode" in
    standalone) ports=(80 443) ;;
    reverse-proxy) ports=("$(proxy_local_port)") ;;
    custom) ports=("$(proxy_http_port)" "$(proxy_https_port)") ;;
  esac
  for port in "${ports[@]}"; do
    [ -n "$port" ] || continue
    if port_listening "$port"; then
      if [ "$proxy_up" = true ]; then doctor_line ok "port ${port} is listening (cms-learn proxy running)"; else doctor_line warn "port ${port} is already in use"; fi
    else
      doctor_line ok "port ${port} is free"
    fi
  done
  if [ -f "$ENV_FILE" ]; then
    local env_mode
    env_mode="$(stat -c %a "$ENV_FILE" 2>/dev/null || true)"
    if [ "$env_mode" = "600" ]; then doctor_line ok "deploy/.env mode 0600"; else doctor_line FAIL "deploy/.env mode is ${env_mode:-unknown}, expected 0600"; failures=$((failures + 1)); fi
    if [ -d "$SECRETS_DIR" ]; then
      local bad_mode=0 entry
      while IFS= read -r entry; do
        [ -n "$entry" ] || continue
        local mode_value="${entry%% *}" path="${entry#* }"
        if [ -d "$path" ]; then [ "$mode_value" = "755" ] || bad_mode=$((bad_mode + 1)); else [ "$mode_value" = "644" ] || bad_mode=$((bad_mode + 1)); fi
      done < <(find "$SECRETS_DIR" -printf '%m %p\n' 2>/dev/null | LC_ALL=C sort)
      if [ "$bad_mode" -eq 0 ]; then doctor_line ok "deploy/secrets modes are files 0644 and directories 0755"; else doctor_line FAIL "${bad_mode} deploy/secrets entry/entries have unexpected modes"; failures=$((failures + 1)); fi
    else
      doctor_line warn "deploy/secrets is not created yet"
    fi
  else
    doctor_line warn "deploy/.env is not created yet"
  fi
  if [ "$proxy_up" = true ] && command -v openssl >/dev/null 2>&1; then
    local tls_port=443 tls_end tls_domain
    tls_domain="$(env_value DOMAIN)"
    [ "$mode" = "custom" ] && tls_port="$(proxy_https_port)"
    if [ -n "$tls_domain" ] && [ -n "$tls_port" ]; then
      tls_end="$(printf '' | openssl s_client -connect "127.0.0.1:${tls_port}" -servername "$tls_domain" 2>/dev/null | openssl x509 -noout -enddate 2>/dev/null || true)"
      if [ -n "$tls_end" ]; then
        if printf '' | openssl s_client -connect "127.0.0.1:${tls_port}" -servername "$tls_domain" 2>/dev/null | openssl x509 -noout -checkend 604800 >/dev/null 2>&1; then
          doctor_line ok "TLS certificate healthy (${tls_end})"
        else
          doctor_line FAIL "TLS certificate expires within 7 days (${tls_end})"
          failures=$((failures + 1))
        fi
      else
        doctor_line warn "TLS certificate not readable on 127.0.0.1:${tls_port} (reverse-proxy mode or ACME pending)"
      fi
    fi
  else
    doctor_line warn "TLS certificate check skipped (stack not running or openssl unavailable)"
  fi
  printf '\n%d doctor failure(s)\n' "$failures"
  [ "$failures" -eq 0 ]
}

cmd_logs() {
  require_configured
  require_docker
  local service="${1:-}" args=(logs --tail=200)
  if [ -z "$service" ] && [ -t 0 ]; then
    service="$(prompt_value 'Service (blank for all)' '')"
  fi
  if [ -t 1 ]; then args+=(-f); fi
  [ -z "$service" ] || args+=("$service")
  compose "${args[@]}"
}

menu_choice() {
  case "$1" in
    1) cmd_setup ;;
    2) cmd_start ;;
    3) cmd_stop ;;
    4) cmd_restart ;;
    5) cmd_status ;;
    6) cmd_exposure ;;
    7) cmd_user_add ;;
    8) cmd_user_list ;;
    9) cmd_backup ;;
    10) cmd_upgrade ;;
    11) cmd_doctor ;;
    12) cmd_logs ;;
    q|Q) return 2 ;;
    *) return 1 ;;
  esac
}

run_bash_menu() {
  local line
  while :; do
    printf '\ncms-learn operator console\n'
    printf '%s\n' "$(status_header)"
    printf '  1. Guided setup\n  2. Start stack\n  3. Stop stack\n  4. Restart stack\n'
    printf '  5. Show status\n  6. Switch exposure\n  7. Add user\n  8. List users\n'
    printf '  9. Backups\n 10. Upgrade\n 11. Doctor\n 12. Logs\n  q. Quit\n'
    printf 'Choice: '
    IFS= read -r line || { printf '\n'; return 0; }
    [ -n "$line" ] || continue
    if menu_choice "$line"; then
      continue
    else
      local status=$?
      [ "$status" -eq 2 ] && return 0
      printf 'Unknown choice.\n'
    fi
  done
}

ensure_tui_binary() {
  local binary="$REPO_ROOT/build/cli/cms-learn-cli" stale
  if [ -x "$binary" ]; then
    stale="$(find "$REPO_ROOT/cli" -type f -newer "$binary" -print -quit 2>/dev/null || true)"
    if [ -z "$stale" ]; then
      printf '%s\n' "$binary"
      return 0
    fi
  fi
  command -v docker >/dev/null 2>&1 || return 1
  docker info >/dev/null 2>&1 || return 1
  mkdir -p "$REPO_ROOT/build/cli"
  docker build --target export --output "type=local,dest=$REPO_ROOT/build/cli" \
    -f "$REPO_ROOT/cli/Dockerfile" "$REPO_ROOT/cli" >&2 || return 1
  [ -x "$binary" ] || chmod +x "$binary" 2>/dev/null || true
  [ -x "$binary" ] || return 1
  printf '%s\n' "$binary"
}

run_default() {
  local binary
  if [ "${CMS_LEARN_NO_TUI:-0}" != "1" ] && [ -t 0 ] && [ -t 1 ]; then
    if binary="$(ensure_tui_binary 2>/dev/null)"; then
      export CMS_LEARN_HEADER
      CMS_LEARN_HEADER="$(status_header)"
      CMS_LEARN_ROOT="$REPO_ROOT" exec "$binary"
    fi
    warn "Rust TUI binary is unavailable; using the plain Bash menu"
  fi
  run_bash_menu
}
