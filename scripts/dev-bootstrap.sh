#!/usr/bin/env bash
# Idempotent local development bootstrap (ADR 0091).
#
# Generates ephemeral local deploy/.env and deploy/secrets/* files for `make dev-up`.
# Never overwrites existing files unless --force is passed. Never use generated dev secrets
# in production.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
deploy_dir="${repo_root}/deploy"
secrets_dir="${deploy_dir}/secrets"
force=0

if [ "${1:-}" = "--force" ]; then
  force=1
fi

command -v openssl >/dev/null 2>&1 || {
  printf 'dev-bootstrap FAILED: openssl is required\n' >&2
  exit 1
}

write_secret() {
  local path="$1" mode="$2" generator="$3"
  if [ -e "$path" ] && [ "$force" -eq 0 ]; then
    return 0
  fi
  mkdir -p "$(dirname "$path")"
  eval "$generator" > "$path"
  chmod "$mode" "$path"
}

mkdir -p "${secrets_dir}/roles" "${secrets_dir}/s3_keys"

# Per-role PostgreSQL passwords and matching .pgpass files.
roles=(
  auth_migrator auth_app
  control_migrator control_app control_audit_writer
  bank_migrator bank_app
  classroom_migrator classroom_app
  submission_migrator submission_app
  generator_migrator generator_app
)
for role in "${roles[@]}"; do
  write_secret "${secrets_dir}/roles/${role}.password" 0644 "openssl rand -hex 24"
done

pgpass_line() {
  local db="$1" user="$2" pass_file="$3"
  printf 'database:5432:%s:%s:%s\n' "$db" "$user" "$(cat "$pass_file")"
}

owner_pw_file="${secrets_dir}/.owner.password.dev"
write_secret "$owner_pw_file" 0600 "openssl rand -hex 24"
owner_pw="$(cat "$owner_pw_file")"

if [ ! -e "${secrets_dir}/owner.pgpass" ] || [ "$force" -eq 1 ]; then
  printf 'database:5432:*:cmslearn:%s\n' "$owner_pw" > "${secrets_dir}/owner.pgpass"
  chmod 0644 "${secrets_dir}/owner.pgpass"
fi
for svc in auth bank classroom submission generator; do
  if [ ! -e "${secrets_dir}/${svc}.pgpass" ] || [ "$force" -eq 1 ]; then
    pgpass_line "cms_${svc}" "cms_${svc}_app" "${secrets_dir}/roles/${svc}_app.password" > "${secrets_dir}/${svc}.pgpass"
    chmod 0644 "${secrets_dir}/${svc}.pgpass"
  fi
done
if [ ! -e "${secrets_dir}/control.pgpass" ] || [ "$force" -eq 1 ]; then
  {
    pgpass_line "cms_control" "cms_control_app" "${secrets_dir}/roles/control_app.password"
    pgpass_line "cms_control" "cms_control_audit_writer" "${secrets_dir}/roles/control_audit_writer.password"
  } > "${secrets_dir}/control.pgpass"
  chmod 0644 "${secrets_dir}/control.pgpass"
fi

# Split seal keys (auth, control, generator) and audit checkpoint signing key.
write_secret "${secrets_dir}/auth_seal_master_key" 0644 "openssl rand -hex 32"
write_secret "${secrets_dir}/control_seal_master_key" 0644 "openssl rand -hex 32"
write_secret "${secrets_dir}/generator_seal_key" 0644 "openssl rand -hex 32"
write_secret "${secrets_dir}/audit_checkpoint_signing_key" 0644 "openssl rand -hex 32"

# Per-bucket Garage S3 key pairs (isolated WAL-G key vs app/judge/generator keys).
for key_name in walg-writer bank-rw submission-rw judge-ro generator-rw; do
  write_secret "${secrets_dir}/s3_keys/${key_name}.access_key_id" 0644 "printf 'GK'; openssl rand -hex 12"
  write_secret "${secrets_dir}/s3_keys/${key_name}.secret_access_key" 0644 "openssl rand -hex 32"
done

# Offsite backup placeholders (local dev never uploads offsite unless overridden).
write_secret "${secrets_dir}/restic.password" 0644 "openssl rand -hex 24"
write_secret "${secrets_dir}/offsite.s3.access_key_id" 0644 "printf 'DEVOFFSITE'; openssl rand -hex 8"
write_secret "${secrets_dir}/offsite.s3.secret_access_key" 0644 "openssl rand -hex 32"
if [ ! -e "${secrets_dir}/walg_pg_public_key.asc" ] || [ "$force" -eq 1 ]; then
  printf '%s\n' \
    '-----BEGIN PGP PUBLIC KEY BLOCK-----' \
    'dev-bootstrap placeholder public key; replace with real PGP public key for WAL-G encryption' \
    '-----END PGP PUBLIC KEY BLOCK-----' > "${secrets_dir}/walg_pg_public_key.asc"
  chmod 0644 "${secrets_dir}/walg_pg_public_key.asc"
fi

# step-ca, Garage, Valkey, NATS, ClickHouse secrets.
write_secret "${secrets_dir}/step_ca.password" 0644 "openssl rand -hex 24"
write_secret "${secrets_dir}/step_ca_provisioner_password" 0644 "openssl rand -hex 24"
write_secret "${secrets_dir}/garage.rpc" 0644 "openssl rand -hex 32"
write_secret "${secrets_dir}/garage.admin" 0644 "openssl rand -hex 32"
write_secret "${secrets_dir}/valkey.password" 0644 "openssl rand -hex 24"
valkey_pw="$(cat "${secrets_dir}/valkey.password")"
if [ ! -e "${secrets_dir}/valkey.acl" ] || [ "$force" -eq 1 ]; then
  printf 'user default on >%s ~* &* +@all\n' "$valkey_pw" > "${secrets_dir}/valkey.acl"
  chmod 0644 "${secrets_dir}/valkey.acl"
fi
if [ ! -e "${secrets_dir}/nats.auth.conf" ] || [ "$force" -eq 1 ]; then
  printf '# Local dev NATS authorization include (replace with scoped per-service ACLs for production).\n' > "${secrets_dir}/nats.auth.conf"
  chmod 0644 "${secrets_dir}/nats.auth.conf"
fi
write_secret "${secrets_dir}/clickhouse.password" 0644 "openssl rand -hex 24"

# Render deploy/.env if absent (or --force).
if [ ! -e "${deploy_dir}/.env" ] || [ "$force" -eq 1 ]; then
  crowdsec_key="$(openssl rand -hex 24)"
  grafana_pw="$(openssl rand -hex 16)"
  clickhouse_pw="$(cat "${secrets_dir}/clickhouse.password")"
  sed \
    -e "s|^DEPLOYMENT_ENV=.*|DEPLOYMENT_ENV=development|" \
    -e "s|^DOMAIN=.*|DOMAIN=localhost|" \
    -e "s|^ACME_EMAIL=.*|ACME_EMAIL=dev@localhost|" \
    -e "s|^POSTGRES_PASSWORD=.*|POSTGRES_PASSWORD=${owner_pw}|" \
    -e "s|^CROWDSEC_API_KEY=.*|CROWDSEC_API_KEY=${crowdsec_key}|" \
    -e "s|^GRAFANA_PASSWORD=.*|GRAFANA_PASSWORD=${grafana_pw}|" \
    -e "s|^CLICKHOUSE_PASSWORD=.*|CLICKHOUSE_PASSWORD=${clickhouse_pw}|" \
    -e "s|^CMS_ADMIN_MTLS_OPS_RO_SANS=.*|CMS_ADMIN_MTLS_OPS_RO_SANS=cms-ops-dev-ro|" \
    -e "s|^CMS_ADMIN_MTLS_OPS_ADMIN_SANS=.*|CMS_ADMIN_MTLS_OPS_ADMIN_SANS=cms-ops-dev-admin|" \
    -e "s|^GENERATOR_EXECUTION_MODE=.*|GENERATOR_EXECUTION_MODE=delegate|" \
    "${deploy_dir}/.env.example" > "${deploy_dir}/.env"
  chmod 0600 "${deploy_dir}/.env"
fi

printf 'dev-bootstrap: OK (ephemeral local deploy/.env and deploy/secrets/* ready)\n'
