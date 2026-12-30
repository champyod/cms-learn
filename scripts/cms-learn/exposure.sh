#!/usr/bin/env bash
# Exposure mode switching: private (maintenance-gated / admin-only) and public.

exposure_public_is_allowed() {
  backup_is_configured
}

write_exposure() {
  local mode="$1"
  write_atomic "$RUNTIME_DIR/exposure" "$mode" 0644
  write_runtime_config
}

cmd_exposure() {
  require_configured
  local target="${1:-}" current
  current="$(exposure_mode)"
  if [ -z "$target" ]; then
    target="$(prompt_value "Exposure mode [private/public]" "$current")"
  else
    shift || true
  fi
  case "$target" in
    private|public) ;;
    *) die "exposure mode must be private or public" ;;
  esac
  if [ "$target" = "public" ] && ! exposure_public_is_allowed; then
    die "public exposure needs offsite backups (S3 + PGP public key): run ./cms-learn backup setup first"
  fi
  write_exposure "$target"
  reload_proxy
  if [ "$target" = "private" ]; then
    printf 'Exposure set to private (maintenance page for public routes; /admin stays reachable).\n'
  else
    printf 'Exposure set to public.\n'
  fi
}
