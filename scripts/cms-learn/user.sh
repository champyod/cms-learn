#!/usr/bin/env bash
# Account creation and listing through the running auth service over mTLS gRPC.

require_auth_running() {
  require_docker
  compose ps -q auth >/dev/null 2>&1 || true
  [ -n "$(compose ps -q auth 2>/dev/null || true)" ] || die "the auth service is not running; run ./cms-learn start first"
}

valid_email() {
  local email="$1"
  case "$email" in
    *@*.*) ;;
    *) return 1 ;;
  esac
  case "$email" in
    *' '*|*$'\t'*) return 1 ;;
  esac
  return 0
}

cmd_user_add() {
  require_configured
  require_auth_running
  local email username role password output
  while :; do
    email="$(prompt_value 'Email address' '')"
    valid_email "$email" && break
    printf 'Enter a valid email address.\n' >&2
  done
  while :; do
    username="$(prompt_value 'Username (display name)' '')"
    [ "${#username}" -le 128 ] && break
    printf 'Username must be at most 128 characters.\n' >&2
  done
  while :; do
    role="$(prompt_value 'Role [admin/teacher/student]' 'admin')"
    case "$role" in admin|teacher|student) break ;; esac
    printf 'Choose admin, teacher or student.\n' >&2
  done
  password="$(prompt_secret 'Password (hidden): ')"
  [ "${#password}" -ge 12 ] || die "password must be at least 12 characters"
  output="$(printf '%s\n' "$password" | compose exec -T auth /usr/local/bin/cms_auth create-account \
    --email "$email" --username "$username" --role "$role" 2>&1)" || {
    unset password
    die "account creation failed: $output"
  }
  unset password
  printf 'Created %s account %s (%s): %s\n' "$role" "$username" "$email" "$output"
}

cmd_user_list() {
  require_configured
  require_auth_running
  local output
  output="$(compose exec -T auth /usr/local/bin/cms_auth list-accounts 2>&1)" || die "account listing failed: $output"
  if [ -z "$output" ]; then
    info "No accounts yet. Run ./cms-learn user add."
    return 0
  fi
  printf '%-8s %-8s %-32s %-20s %s\n' ROLE STATUS EMAIL USERNAME PRINCIPAL_ID
  printf '%s\n' "$output" | awk -F'\t' 'NF >= 5 { printf "%-8s %-8s %-32s %-20s %s\n", $1, $2, $3, $4, $5 }'
}

cmd_user() {
  local subcommand="${1:-}"
  [ "$#" -gt 0 ] && shift || true
  case "$subcommand" in
    add) cmd_user_add "$@" ;;
    list) cmd_user_list "$@" ;;
    "")
      if [ -t 0 ]; then
        local choice
        choice="$(prompt_value 'User action [add/list]' 'add')"
        case "$choice" in
          add) cmd_user_add ;;
          list) cmd_user_list ;;
          *) die "choose add or list" ;;
        esac
      else
        die "usage: ./cms-learn user [add|list]"
      fi
      ;;
    -h|--help) info "usage: ./cms-learn user add | ./cms-learn user list" ;;
    *) die "unknown user subcommand: $subcommand" ;;
  esac
}
