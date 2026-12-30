#!/usr/bin/env bash
# Offsite backup configuration and status.

backup_state() {
  local value=""
  [ -f "$RUNTIME_DIR/backup-state" ] && value="$(cat "$RUNTIME_DIR/backup-state")"
  case "$value" in
    configured|deferred) printf '%s\n' "$value" ;;
    *) printf 'deferred\n' ;;
  esac
}

pgp_key_is_real() {
  local file="$SECRETS_DIR/walg_pg_public_key.asc"
  [ -r "$file" ] || return 1
  grep -q '^-----BEGIN PGP PUBLIC KEY BLOCK-----' "$file" || return 1
  ! grep -qi 'placeholder' "$file" || return 1
  [ "$(grep -c '^-----BEGIN PGP PUBLIC KEY BLOCK-----\|^[A-Za-z0-9+/=]' "$file")" -ge 2 ]
}

offsite_files_are_real() {
  local id_file="$SECRETS_DIR/offsite.s3.access_key_id"
  local secret_file="$SECRETS_DIR/offsite.s3.secret_access_key"
  [ -s "$id_file" ] && [ -s "$secret_file" ] || return 1
  ! grep -q '^DEFERRED$' "$id_file" || return 1
  ! grep -q '^DEFERRED$' "$secret_file" || return 1
}

backup_is_configured() {
  [ "$(backup_state)" = "configured" ] || return 1
  [ "$(env_value BACKUP_DEFERRED)" = "0" ] || return 1
  local restic walg endpoint
  restic="$(env_value RESTIC_REPOSITORY)"
  walg="$(env_value WALG_OFFSITE_S3_PREFIX)"
  endpoint="$(env_value OFFSITE_S3_ENDPOINT)"
  [ -n "$restic" ] && [ -n "$walg" ] && [ -n "$endpoint" ] || return 1
  case "$restic" in *garage:3900*|*offsite.example.com*) return 1 ;; esac
  case "$walg" in *garage:3900*|*offsite.example.com*) return 1 ;; esac
  case "$endpoint" in *garage:3900*|*offsite.example.com*) return 1 ;; esac
  pgp_key_is_real || return 1
  offsite_files_are_real || return 1
  [ -s "$SECRETS_DIR/restic.password" ] || return 1
}

backup_marker_lines() {
  stack_is_up || return 0
  compose exec -T backup sh -c '
    for name in last-success last-failure last-wal-mirror last-wal-mirror-failure; do
      if [ -f "/backups/$name" ]; then printf "%s\t%s\n" "$name" "$(cat "/backups/$name")"; fi
    done
  ' 2>/dev/null || true
}

cmd_backup_status() {
  require_configured
  local state endpoint restic walg marker
  state="$(backup_state)"
  endpoint="$(env_value OFFSITE_S3_ENDPOINT)"
  restic="$(env_value RESTIC_REPOSITORY)"
  walg="$(env_value WALG_OFFSITE_S3_PREFIX)"
  printf 'Backup state: %s\n' "$state"
  if [ "$state" = "deferred" ]; then
    printf 'WARNING: offsite backups are deferred; run ./cms-learn backup setup before public exposure.\n'
    printf 'PGP public key: %s\n' "$( [ "$(backup_state)" = configured ] && echo present || echo pending)"
  else
    printf 'Offsite endpoint: %s\n' "$endpoint"
    printf 'Restic repository: %s\n' "$restic"
    printf 'WAL-G prefix: %s\n' "$walg"
    printf 'PGP public key: %s\n' "$(pgp_key_is_real && echo valid || echo invalid)"
    while IFS=$'\t' read -r marker _; do
      [ -n "$marker" ] || continue
      printf 'Marker: %s\n' "$marker"
    done < <(backup_marker_lines)
  fi
}

cmd_backup_setup() {
  require_configured
  local endpoint restic walg access_id secret_access pgp_file
  endpoint="$(prompt_value 'Offsite S3 endpoint (https://...)' "$(env_value OFFSITE_S3_ENDPOINT)")"
  restic="$(prompt_value 'Restic repository (s3:https://.../cms-learn-garage)' "$(env_value RESTIC_REPOSITORY)")"
  walg="$(prompt_value 'WAL-G offsite S3 prefix (s3://.../wal-g)' "$(env_value WALG_OFFSITE_S3_PREFIX)")"
  access_id="$(prompt_value 'Offsite S3 access key id' '')"
  secret_access="$(prompt_secret 'Offsite S3 secret access key (hidden): ')"
  pgp_file="$(prompt_value 'Path to offline-generated PGP public key' '')"
  [ -r "$pgp_file" ] || die "PGP public key file is not readable: $pgp_file"
  grep -q '^-----BEGIN PGP PUBLIC KEY BLOCK-----' "$pgp_file" || die "file is not a PGP public key block: $pgp_file"
  ! grep -qi 'placeholder' "$pgp_file" || die "PGP public key is still a placeholder: $pgp_file"
  case "$restic" in s3:*) ;; *) die "Restic repository must start with s3:" ;; esac
  case "$walg" in s3://*) ;; *) die "WAL-G prefix must start with s3://" ;; esac
  case "$endpoint$restic$walg" in *garage:3900*|*offsite.example.com*) die "offsite target must not be the local Garage or the example placeholder" ;; esac
  [ -n "$access_id" ] || die "offsite S3 access key id is empty"
  ensure_runtime_dir
  mkdir -p "$SECRETS_DIR"
  chmod 0755 "$SECRETS_DIR"
  printf '%s\n' "$access_id" > "$SECRETS_DIR/offsite.s3.access_key_id"
  printf '%s\n' "$secret_access" > "$SECRETS_DIR/offsite.s3.secret_access_key"
  cp "$pgp_file" "$SECRETS_DIR/walg_pg_public_key.asc"
  chmod 0644 "$SECRETS_DIR/offsite.s3.access_key_id" "$SECRETS_DIR/offsite.s3.secret_access_key" "$SECRETS_DIR/walg_pg_public_key.asc"
  env_set OFFSITE_S3_ENDPOINT "$endpoint"
  env_set RESTIC_REPOSITORY "$restic"
  env_set WALG_OFFSITE_S3_PREFIX "$walg"
  env_set BACKUP_DEFERRED 0
  write_atomic "$RUNTIME_DIR/backup-state" "configured" 0644
  if stack_is_up; then
    compose up -d backup
  fi
  printf 'Offsite backups configured.\n'
}

cmd_backup_run() {
  require_configured
  if [ "$(backup_state)" = "deferred" ]; then
    printf 'WARNING: offsite backups are deferred; run ./cms-learn backup setup first.\n'
    return 0
  fi
  require_docker
  stack_is_up || die "the stack is not running; run ./cms-learn start first"
  compose exec -T -e BACKUP_ONCE=1 backup /usr/local/bin/run.sh
}

cmd_backup() {
  local subcommand="${1:-status}"
  [ "$#" -gt 0 ] && shift
  case "$subcommand" in
    setup) cmd_backup_setup "$@" ;;
    status) cmd_backup_status "$@" ;;
    run) cmd_backup_run "$@" ;;
    -h|--help) info "usage: ./cms-learn backup [setup|status|run]" ;;
    *) die "unknown backup subcommand: $subcommand" ;;
  esac
}
