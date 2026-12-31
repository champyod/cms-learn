#!/usr/bin/env bash
# Guided production setup: identity, ports, exposure, secrets and runtime files.

ensure_secret() {
  local path="$1" mode="$2" bytes="$3"
  if [ ! -s "$path" ]; then
    mkdir -p "$(dirname "$path")"
    (umask 077; openssl rand -hex "$bytes" > "$path")
  fi
  chmod "$mode" "$path"
}

ensure_key_id() {
  local path="$1"
  if [ ! -s "$path" ]; then
    mkdir -p "$(dirname "$path")"
    (umask 077; { printf 'GK'; openssl rand -hex 12; } > "$path")
  fi
  chmod 0644 "$path"
}

write_pgpass() {
  local db="$1" user="$2" password_file="$3" target="$4"
  printf 'database:5432:%s:%s:%s\n' "$db" "$user" "$(cat "$password_file")" > "$target"
  chmod 0644 "$target"
}

generate_secrets() {
  local roles role owner_pw postgres_user clickhouse_pw key_name
  command -v openssl >/dev/null 2>&1 || die "openssl is required"
  mkdir -p "$SECRETS_DIR/roles" "$SECRETS_DIR/s3_keys"
  chmod 0755 "$SECRETS_DIR" "$SECRETS_DIR/roles" "$SECRETS_DIR/s3_keys"
  roles=(auth_migrator auth_app control_migrator control_app control_audit_writer
    bank_migrator bank_app classroom_migrator classroom_app
    submission_migrator submission_app generator_migrator generator_app)
  for role in "${roles[@]}"; do
    ensure_secret "$SECRETS_DIR/roles/${role}.password" 0644 24
  done
  postgres_user="$(env_value POSTGRES_USER)"
  : "${postgres_user:=cmslearn}"
  owner_pw="$(env_value POSTGRES_PASSWORD)"
  if [ -z "$owner_pw" ]; then
    owner_pw="$(openssl rand -hex 24)"
  fi
  printf 'database:5432:*:%s:%s\n' "$postgres_user" "$owner_pw" > "$SECRETS_DIR/owner.pgpass"
  chmod 0644 "$SECRETS_DIR/owner.pgpass"
  for svc in auth bank classroom submission generator; do
    write_pgpass "cms_${svc}" "cms_${svc}_app" "$SECRETS_DIR/roles/${svc}_app.password" "$SECRETS_DIR/${svc}.pgpass"
  done
  {
    printf 'database:5432:cms_control:cms_control_app:%s\n' "$(cat "$SECRETS_DIR/roles/control_app.password")"
    printf 'database:5432:cms_control:cms_control_audit_writer:%s\n' "$(cat "$SECRETS_DIR/roles/control_audit_writer.password")"
  } > "$SECRETS_DIR/control.pgpass"
  chmod 0644 "$SECRETS_DIR/control.pgpass"
  ensure_secret "$SECRETS_DIR/auth_seal_master_key" 0644 32
  ensure_secret "$SECRETS_DIR/control_seal_master_key" 0644 32
  ensure_secret "$SECRETS_DIR/generator_seal_key" 0644 32
  ensure_secret "$SECRETS_DIR/audit_checkpoint_signing_key" 0644 32
  for key_name in walg-writer bank-rw submission-rw judge-ro generator-rw; do
    ensure_key_id "$SECRETS_DIR/s3_keys/${key_name}.access_key_id"
    ensure_secret "$SECRETS_DIR/s3_keys/${key_name}.secret_access_key" 0644 32
  done
  ensure_secret "$SECRETS_DIR/restic.password" 0644 24
  if [ ! -s "$SECRETS_DIR/offsite.s3.access_key_id" ]; then
    printf 'DEFERRED\n' > "$SECRETS_DIR/offsite.s3.access_key_id"
  fi
  if [ ! -s "$SECRETS_DIR/offsite.s3.secret_access_key" ]; then
    printf 'DEFERRED\n' > "$SECRETS_DIR/offsite.s3.secret_access_key"
  fi
  chmod 0644 "$SECRETS_DIR/offsite.s3.access_key_id" "$SECRETS_DIR/offsite.s3.secret_access_key"
  if [ ! -s "$SECRETS_DIR/walg_pg_public_key.asc" ]; then
    printf '%s\n' '-----BEGIN PGP PUBLIC KEY BLOCK-----' \
      'cms-learn placeholder public key; configure with ./cms-learn backup setup' \
      '-----END PGP PUBLIC KEY BLOCK-----' > "$SECRETS_DIR/walg_pg_public_key.asc"
  fi
  chmod 0644 "$SECRETS_DIR/walg_pg_public_key.asc"
  ensure_secret "$SECRETS_DIR/step_ca.password" 0644 24
  ensure_secret "$SECRETS_DIR/step_ca_provisioner_password" 0644 24
  ensure_secret "$SECRETS_DIR/garage.rpc" 0644 32
  ensure_secret "$SECRETS_DIR/garage.admin" 0644 32
  ensure_secret "$SECRETS_DIR/valkey.password" 0644 24
  printf 'user default on >%s ~* &* +@all\n' "$(cat "$SECRETS_DIR/valkey.password")" > "$SECRETS_DIR/valkey.acl"
  chmod 0644 "$SECRETS_DIR/valkey.acl"
  if [ ! -s "$SECRETS_DIR/nats.auth.conf" ]; then
    printf '# cms-learn production NATS authorization include.\n' > "$SECRETS_DIR/nats.auth.conf"
  fi
  chmod 0644 "$SECRETS_DIR/nats.auth.conf"
  ensure_secret "$SECRETS_DIR/clickhouse.password" 0644 24
  find "$SECRETS_DIR" -type d -exec chmod 0755 {} +
  find "$SECRETS_DIR" -type f -exec chmod 0644 {} +
}

parse_setup_flags() {
  SETUP_DOMAIN=""
  SETUP_EMAIL=""
  SETUP_PROFILE=""
  SETUP_MODE=""
  SETUP_LOCAL_PORT=""
  SETUP_HTTP_PORT=""
  SETUP_HTTPS_PORT=""
  SETUP_EXPOSURE=""
  SETUP_BACKUP=""
  SETUP_START="auto"
  SETUP_USER="auto"
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --domain) SETUP_DOMAIN="${2:?missing value}"; shift 2 ;;
      --email) SETUP_EMAIL="${2:?missing value}"; shift 2 ;;
      --profile) SETUP_PROFILE="${2:?missing value}"; shift 2 ;;
      --mode) SETUP_MODE="${2:?missing value}"; shift 2 ;;
      --port) SETUP_LOCAL_PORT="${2:?missing value}"; shift 2 ;;
      --http-port) SETUP_HTTP_PORT="${2:?missing value}"; shift 2 ;;
      --https-port) SETUP_HTTPS_PORT="${2:?missing value}"; shift 2 ;;
      --exposure) SETUP_EXPOSURE="${2:?missing value}"; shift 2 ;;
      --defer-backup) SETUP_BACKUP="defer"; shift ;;
      --configure-backup) SETUP_BACKUP="configure"; shift ;;
      --start) SETUP_START="yes"; shift ;;
      --no-start) SETUP_START="no"; shift ;;
      --user-now) SETUP_USER="yes"; shift ;;
      --no-user) SETUP_USER="no"; shift ;;
      -h|--help)
        info "usage: ./cms-learn setup [--domain H] [--email E] [--profile obs-lean|obs-apm]"
        info "       [--mode standalone|reverse-proxy|custom] [--port N] [--http-port N] [--https-port N]"
        info "       [--exposure private|public] [--defer-backup|--configure-backup] [--start|--no-start] [--user-now|--no-user]"
        exit 0 ;;
      *) die "unknown setup flag: $1" ;;
    esac
  done
}

setup_ports() {
  local busy80=false busy443=false mode choice recommended
  port_listening 80 && busy80=true
  port_listening 443 && busy443=true
  printf 'Listening now: 80=%s 443=%s\n' "$( [ "$busy80" = true ] && echo busy || echo free)" \
    "$( [ "$busy443" = true ] && echo busy || echo free)"
  mode="${SETUP_MODE}"
  if [ -z "$mode" ]; then
    if [ "$busy80" = false ] && [ "$busy443" = false ]; then
      recommended=1
    else
      recommended=2
    fi
    if [ ! -t 0 ]; then
      if [ "$recommended" = 1 ]; then mode="standalone"; else mode="reverse-proxy"; fi
    else
      while :; do
        printf 'Networking: [1] standalone HTTPS on 80/443%s [2] behind existing host reverse proxy %s [3] custom HTTP/HTTPS ports\n' \
          "$( [ "$recommended" = 1 ] && echo ' (recommended)' || true)" \
          "$( [ "$recommended" = 2 ] && echo '(recommended)' || true)" >&2
        choice="$(prompt_value 'Choice' "$recommended")"
        case "$choice" in
          1|standalone) mode="standalone"; break ;;
          2|reverse-proxy|external-proxy|external-proxy-port) mode="reverse-proxy"; break ;;
          3|custom) mode="custom"; break ;;
          *) printf 'Choose 1, 2 or 3.\n' >&2 ;;
        esac
      done
    fi
  fi
  case "$mode" in
    standalone|standalone-edge) mode="standalone" ;;
    reverse-proxy|external-proxy|external-proxy-port) mode="reverse-proxy" ;;
    custom) ;;
    *) die "unknown setup mode: $mode" ;;
  esac
  case "$mode" in
    standalone) ;;
    reverse-proxy)
      local default_port
      if [ -n "$SETUP_LOCAL_PORT" ]; then
        default_port="$SETUP_LOCAL_PORT"
      else
        default_port="$(find_free_port 18080)"
      fi
      while ! port_usable "$default_port"; do
        [ -t 0 ] || die "127.0.0.1 port ${default_port} is already in use"
        default_port="$(prompt_value 'Free 127.0.0.1 port for cms-learn proxy' "$default_port")"
      done
      env_set CMS_PROXY_LOCAL_PUBLISH "$default_port"
      ;;
    custom)
      local http_port https_port
      http_port="${SETUP_HTTP_PORT:-$(find_free_port 8080)}"
      while ! port_usable "$http_port"; do
        [ -t 0 ] || die "host HTTP port ${http_port} is already in use"
        http_port="$(prompt_value 'Host HTTP port' "$http_port")"
      done
      https_port="${SETUP_HTTPS_PORT:-$(find_free_port $((http_port + 1)))}"
      while [ "$https_port" = "$http_port" ] || ! port_usable "$https_port"; do
        [ -t 0 ] || die "host HTTPS port ${https_port} is already in use or equals the HTTP port"
        https_port="$(prompt_value 'Host HTTPS port' "$https_port")"
      done
      env_set CMS_PROXY_HTTP_PUBLISH "$http_port"
      env_set CMS_PROXY_HTTPS_PUBLISH "$https_port"
      ;;
  esac
  write_atomic "$RUNTIME_DIR/proxy-mode" "$mode" 0644
  printf 'Selected networking mode: %s\n' "$mode"
}

write_env_file() {
  local profile domain email owner_pw crowdsec_key grafana_pw clickhouse_pw commit deferred temp upstream
  profile="$(env_value COMPOSE_PROFILES)"; : "${profile:=${SETUP_PROFILE:-obs-lean}}"
  domain="${SETUP_DOMAIN:-$(env_value DOMAIN)}"
  email="${SETUP_EMAIL:-$(env_value ACME_EMAIL)}"
  owner_pw="$(env_value POSTGRES_PASSWORD)"
  if [ -z "$owner_pw" ]; then owner_pw="$(cat "$SECRETS_DIR/owner.pgpass" | sed 's/.*://')"; fi
  crowdsec_key="$(env_value CROWDSEC_API_KEY)"; : "${crowdsec_key:=$(openssl rand -hex 24)}"
  grafana_pw="$(env_value GRAFANA_PASSWORD)"; : "${grafana_pw:=$(openssl rand -hex 16)}"
  clickhouse_pw="$(cat "$SECRETS_DIR/clickhouse.password")"
  commit="$(git -C "$REPO_ROOT" rev-parse --short HEAD 2>/dev/null || echo local)"
  deferred="$(env_value BACKUP_DEFERRED)"; : "${deferred:=1}"
  upstream="${UPSTREAM_TRUSTED_PROXIES:-$(env_value UPSTREAM_TRUSTED_PROXIES)}"
  temp="$(mktemp "$RUNTIME_DIR/.env.new.XXXXXX")"
  umask 077
  sed \
    -e "s|^DEPLOYMENT_ENV=.*|DEPLOYMENT_ENV=production|" \
    -e "s|^COMPOSE_PROFILES=.*|COMPOSE_PROFILES=${profile}|" \
    -e "s|^DOMAIN=.*|DOMAIN=${domain}|" \
    -e "s|^ACME_EMAIL=.*|ACME_EMAIL=${email}|" \
    -e "s|^POSTGRES_PASSWORD=.*|POSTGRES_PASSWORD=${owner_pw}|" \
    -e "s|^CROWDSEC_API_KEY=.*|CROWDSEC_API_KEY=${crowdsec_key}|" \
    -e "s|^GRAFANA_PASSWORD=.*|GRAFANA_PASSWORD=${grafana_pw}|" \
    -e "s|^CLICKHOUSE_PASSWORD=.*|CLICKHOUSE_PASSWORD=${clickhouse_pw}|" \
    -e "s|^GENERATOR_COMMIT=.*|GENERATOR_COMMIT=${commit}|" \
    -e "s|^GENERATOR_EXECUTION_MODE=.*|GENERATOR_EXECUTION_MODE=delegate|" \
    -e "s|^BACKUP_DEFERRED=.*|BACKUP_DEFERRED=${deferred}|" \
    -e "s|^UPSTREAM_TRUSTED_PROXIES=.*|UPSTREAM_TRUSTED_PROXIES=${upstream}|" \
    "$DEPLOY_DIR/.env.example" > "$temp"
  chmod 0600 "$temp"
  mv -f "$temp" "$ENV_FILE"
}

cmd_setup() {
  parse_setup_flags "$@"
  command -v openssl >/dev/null 2>&1 || die "openssl is required"
  command -v ss >/dev/null 2>&1 || die "ss is required for port detection"
  ensure_runtime_dir
  local domain email profile exposure mode backup_choice
  domain="${SETUP_DOMAIN:-$(env_value DOMAIN)}"
  if [ -z "$domain" ]; then
    while :; do
      domain="$(prompt_value 'Public domain name' 'learn.example.com')"
      case "$domain" in *' '*|*'/'*|*':'*) printf 'Use a bare domain name.\n' >&2 ;; *) break ;; esac
    done
  fi
  SETUP_DOMAIN="$domain"
  email="${SETUP_EMAIL:-$(env_value ACME_EMAIL)}"
  if [ -z "$email" ]; then
    while :; do
      email="$(prompt_value 'ACME/TLS contact email' 'admin@example.com')"
      valid_email "$email" && break
      printf 'Enter a valid email address.\n' >&2
    done
  fi
  SETUP_EMAIL="$email"
  profile="${SETUP_PROFILE:-$(profile_name)}"
  if [ -z "$SETUP_PROFILE" ]; then
    while :; do
      profile="$(prompt_value 'Observability profile [obs-lean/obs-apm]' "$profile")"
      case "$profile" in obs-lean|obs-apm) break ;; esac
      printf 'Choose obs-lean or obs-apm.\n' >&2
    done
  fi
  case "$profile" in obs-lean|obs-apm) ;; *) die "profile must be obs-lean or obs-apm" ;; esac
  SETUP_PROFILE="$profile"
  ensure_runtime_dir
  generate_secrets
  write_env_file
  if [ -n "${UPSTREAM_TRUSTED_PROXIES:-}" ]; then
    env_set UPSTREAM_TRUSTED_PROXIES "$(normalize_trusted_proxies)"
  fi
  env_set COMPOSE_PROFILES "$profile"
  env_set DOMAIN "$domain"
  env_set ACME_EMAIL "$email"
  setup_ports
  mode="$(proxy_mode)"
  exposure="${SETUP_EXPOSURE:-$(exposure_mode)}"
  if [ -z "$SETUP_EXPOSURE" ]; then
    while :; do
      exposure="$(prompt_value 'Initial exposure mode [private/public]' "$exposure")"
      case "$exposure" in private|public) break ;; esac
      printf 'Choose private or public.\n' >&2
    done
  fi
  case "$exposure" in private|public) ;; *) die "exposure must be private or public" ;; esac
  backup_choice="${SETUP_BACKUP}"
  if [ -z "$backup_choice" ]; then
    if [ -t 0 ]; then
      if prompt_confirm 'Defer offsite S3 + PGP backups for now (private mode only)?' 'y'; then
        backup_choice="defer"
      else
        backup_choice="configure"
      fi
    elif [ "$exposure" = "private" ]; then
      backup_choice="defer"
    else
      backup_choice="configure"
    fi
  fi
  if [ "$backup_choice" = "defer" ] && [ "$exposure" = "public" ]; then
    backup_choice="configure"
  fi
  env_set BACKUP_DEFERRED 1
  write_atomic "$RUNTIME_DIR/backup-state" "deferred" 0644
  write_runtime_config
  if [ "$backup_choice" = "configure" ]; then
    cmd_backup_setup
  fi
  write_atomic "$RUNTIME_DIR/exposure" "$exposure" 0644
  print_mode_summary
  if [ "$mode" = "reverse-proxy" ]; then
    print_reverse_proxy_snippet
  fi
  local start_now=yes
  if [ "$SETUP_START" = "no" ]; then
    start_now=no
  elif [ "$SETUP_START" = "auto" ] && [ -t 0 ]; then
    prompt_confirm 'Start the stack now?' 'y' || start_now=no
  fi
  if [ "$start_now" = "yes" ]; then
    cmd_start
    if [ "$SETUP_USER" = "yes" ] || { [ "$SETUP_USER" = "auto" ] && [ -t 0 ] && prompt_confirm 'Create a user now?' 'y'; }; then
      cmd_user_add
    fi
  fi
}
