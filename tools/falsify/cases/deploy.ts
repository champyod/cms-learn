import type { FalsifyCase, Gate } from "../contract.ts";

const red = (message: string): FalsifyCase["expect"] => ({ status: "non-zero", message, messageMatch: "case-insensitive" });

const HARDENING_ANCHOR = "x-hardening: &hardening\n  restart: unless-stopped\n  read_only: true\n  cap_drop: [ALL]\n";
const GUARD_ANCHOR = "x-guard-dep: &guard-dep\n  obs-guard: { condition: service_completed_successfully }\n";
const NON_EXEMPT_HANDLE = "\thandle {\n\t\tcrowdsec\n\t\tappsec\n\t\treverse_proxy gateway:8080\n\t}\n";
const JUDGE_NETWORKS =
  "      - /tmp:rw,exec,nosuid,nodev,size=64m,mode=1777\n    networks: [internal]\n    healthcheck:\n      test: [\"CMD-SHELL\", \"test -f /run/cmslearn/judge-ready\"]\n";
const BACKUP_RESTIC_ENV =
  "      WALG_PGP_KEY_PATH: /run/secrets/walg_pg_public_key\n      RESTIC_REPOSITORY: ${RESTIC_REPOSITORY:?set RESTIC_REPOSITORY in .env}";

/// The deployment gate against the Wave 6 single-server contract (ADR 0084/0085 and the t7 repairs).
/// Every case plants one defect in the staged deploy tree and requires tools/check-deploy.sh to reject
/// the tree naming that defect: observability guard/startup/profile routing, per-service step-ca
/// identities and issuance, Caddy bouncer+appsec wiring, Garage/NATS/Valkey config, time-based WAL-G
/// retention, PITR restore drill, backup health markers, non-root tmpfs, and roles.sql bootstrap.
export const DEPLOY_GATE: Gate = {
  id: "deploy",
  stage: ["deploy"],
  command: { command: "bash", args: ["{repo}/tools/check-deploy.sh"], env: { DEPLOY_DIR: "{root}/deploy" } },
  cases: [
    { name: "control", expect: { status: "zero" } },
    // ── observability guard matrix, startup wiring, profile routing and retention ───────────────
    {
      name: "obs-guard-accepts-both-profiles",
      plant: [{ kind: "patch", path: "deploy/obs-guard.sh", find: 'if [ "$has_lean" -eq 1 ] && [ "$has_apm" -eq 1 ]; then', replace: 'if [ "$has_lean" -eq 1 ] && [ "$has_apm" -eq 1 ] && false; then' }],
      expect: red("obs-guard accepted both profiles"),
    },
    {
      name: "obs-guard-accepts-empty-in-production",
      plant: [{ kind: "patch", path: "deploy/obs-guard.sh", find: '  if [ "$ENV_NAME" = "production" ]; then', replace: "  if false; then" }],
      expect: red("obs-guard accepted empty profile in production"),
    },
    {
      name: "obs-guard-accepts-unknown-profile",
      plant: [{ kind: "patch", path: "deploy/obs-guard.sh", find: '    *) unknown="${unknown}${unknown:+, }${entry}" ;;', replace: "    *) has_lean=1 ;;" }],
      expect: red("obs-guard accepted unknown profile"),
    },
    {
      name: "services-do-not-wait-for-obs-guard",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: GUARD_ANCHOR, replace: "x-guard-dep: &guard-dep {}\n" }],
      expect: red("does not wait for obs-guard (condition service_completed_successfully)"),
    },
    {
      name: "obs-guard-restarts-instead-of-aborting",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "  obs-guard:\n    <<: *hardening\n    restart: \"no\"\n", replace: "  obs-guard:\n    <<: *hardening\n    restart: unless-stopped\n" }],
      expect: red("obs-guard must exit without restart so a bad profile aborts startup"),
    },
    {
      name: "obs-lean-metrics-pipeline-misrouted",
      plant: [{ kind: "patch", path: "deploy/otel/collector-lean.yaml", find: "      exporters: [otlphttp/victoriametrics]\n", replace: "      exporters: [otlphttp/victoriatraces]\n" }],
      expect: red("obs-lean metrics pipeline is not routed to victoriametrics"),
    },
    {
      name: "obs-apm-logs-pipeline-misrouted",
      plant: [
        {
          kind: "patch",
          path: "deploy/otel/collector-apm.yaml",
          find: "    logs:\n      receivers: [otlp]\n      processors: [memory_limiter, batch]\n      exporters: [otlp/signoz]\n",
          replace: "    logs:\n      receivers: [otlp]\n      processors: [memory_limiter, batch]\n      exporters: [debug]\n",
        },
      ],
      expect: red("obs-apm logs pipeline is not routed to signoz-otel-collector"),
    },
    {
      name: "obs-apm-log-retention-wrong",
      plant: [
        {
          kind: "patch",
          path: "deploy/obs-apm/retention.sql",
          find: "ALTER TABLE IF EXISTS signoz_logs.logs_v2\n  MODIFY TTL toDateTime(toUInt64(timestamp) / 1000000000) + INTERVAL 14 DAY;",
          replace: "ALTER TABLE IF EXISTS signoz_logs.logs_v2\n  MODIFY TTL toDateTime(toUInt64(timestamp) / 1000000000) + INTERVAL 30 DAY;",
        },
      ],
      expect: red("obs-apm retention.sql does not enforce 14d logs (signoz_logs.logs_v2)"),
    },
    {
      name: "signoz-retention-does-not-apply-sql",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    entrypoint: [\"/bin/bash\", \"/etc/cms-learn/apply-retention.sh\"]\n", replace: "    entrypoint: [\"/bin/bash\", \"/etc/cms-learn/noop.sh\"]\n" }],
      expect: red("signoz-retention does not apply the mounted retention.sql"),
    },
    {
      name: "obs-lean-metrics-retention-shortened",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - -retentionPeriod=30d\n", replace: "      - -retentionPeriod=7d\n" }],
      expect: red("obs-lean metrics retention is 7d, expected 30d"),
    },
    {
      name: "service-assigned-to-both-observability-profiles",
      plant: [{ kind: "replaceAll", path: "deploy/docker-compose.yml", find: 'profiles: ["obs-lean"]', replace: 'profiles: ["obs-lean", "obs-apm"]', matches: 5 }],
      expect: red("is assigned to both observability profiles"),
    },
    // ── step-ca: per-service identities, real init flow, 12h renewal ────────────────────────────
    {
      name: "step-ca-leaf-ttl-shortened",
      plant: [{ kind: "patch", path: "deploy/step-ca/claims.json", find: '"maxTLSCertDuration": "24h"', replace: '"maxTLSCertDuration": "12h"' }],
      expect: red("step-ca leaf certificates are not 24h (claims.json default/max TLSCertDuration)"),
    },
    {
      name: "step-ca-renewal-after-expiry",
      plant: [{ kind: "patch", path: "deploy/step-ca/claims.json", find: '"renew_interval_hours": 12', replace: '"renew_interval_hours": 48' }],
      expect: red("step-ca renewal interval does not run before the 24h leaf expiry"),
    },
    {
      name: "step-ca-placeholder-config-tracked",
      plant: [{ kind: "write", path: "deploy/step-ca/ca.json", content: "{\n  \"key\": \"generated-by-step-ca-init\"\n}\n" }],
      expect: red("step-ca config tracks placeholder key material"),
    },
    {
      name: "service-wrong-mtls-identity",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_MTLS_IDENTITY: cms-auth\n", replace: "      CMS_MTLS_IDENTITY: cms-bank\n" }],
      expect: red("auth does not declare its own mTLS identity (cms-auth)"),
    },
    {
      name: "service-mounts-another-services-certificate",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - step-ca-cert-auth:/var/lib/cms-learn/tls:ro\n", replace: "      - step-ca-cert-bank:/var/lib/cms-learn/tls:ro\n" }],
      expect: red("auth does not mount its own step-ca leaf certificate volume"),
    },
    {
      name: "certificate-issuance-loop-removed",
      plant: [{ kind: "replaceAll", path: "deploy/step-ca/issue-certs.sh", find: "sleep ", replace: "wait ", matches: 2 }],
      expect: red("no certificate issuance/renewal loop for per-service identities"),
    },
    // ── edge: Caddy bouncer + appsec, exemptions, hidden 404 ────────────────────────────────────
    {
      name: "non-exempt-handle-drops-appsec",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: NON_EXEMPT_HANDLE, replace: "\thandle {\n\t\tcrowdsec\n\t\treverse_proxy gateway:8080\n\t}\n" }],
      expect: red("the non-exempt Caddy handler never invokes the appsec directive"),
    },
    {
      name: "non-exempt-handle-drops-bouncer",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: NON_EXEMPT_HANDLE, replace: "\thandle {\n\t\tappsec\n\t\treverse_proxy gateway:8080\n\t}\n" }],
      expect: red("the non-exempt Caddy handler does not apply the CrowdSec bouncer"),
    },
    {
      name: "caddy-appsec-not-ordered",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: "\torder appsec after crowdsec\n", replace: "" }],
      expect: red("Caddyfile does not order the appsec directive"),
    },
    {
      name: "caddy-hard-fails-disabled",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: "\t\tenable_hard_fails\n", replace: "" }],
      expect: red("Caddyfile does not enable CrowdSec hard fails"),
    },
    {
      name: "caddy-appsec-fail-open-token-rejected",
      plant: [
        {
          kind: "patch",
          path: "deploy/Caddyfile",
          find: "\t\tenable_hard_fails\n\t\tappsec_max_body_bytes 2097152\n",
          replace: "\t\tenable_hard_fails\n\t\tappsec_fail_open\n\t\tappsec_max_body_bytes 2097152\n",
        },
      ],
      expect: red("Caddyfile sets appsec_fail_open; AppSec body inspection must remain fail closed"),
    },
    {
      name: "exempt-route-drops-bouncer",
      plant: [
        {
          kind: "patch",
          path: "deploy/Caddyfile",
          find: "\thandle @exempt_roster {\n\t\tcrowdsec\n\t\trequest_body {\n\t\t\tmax_size 2MiB\n",
          replace: "\thandle @exempt_roster {\n\t\trequest_body {\n\t\t\tmax_size 2MiB\n",
        },
      ],
      expect: red("exempt route group @exempt_roster omits the CrowdSec bouncer"),
    },
    {
      name: "exempt-route-runs-appsec",
      plant: [
        {
          kind: "patch",
          path: "deploy/Caddyfile",
          find: "\thandle @exempt_source {\n\t\tcrowdsec\n\t\trequest_body {\n\t\t\tmax_size 1MiB\n",
          replace: "\thandle @exempt_source {\n\t\tcrowdsec\n\t\tappsec\n\t\trequest_body {\n\t\t\tmax_size 1MiB\n",
        },
      ],
      expect: red("exempt route group @exempt_source still runs CrowdSec AppSec"),
    },
    {
      name: "exempt-route-loses-body-size-cap",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: "\t\t\tmax_size 2MiB\n", replace: "" }],
      expect: red("exempt route group @exempt_roster lacks a compensating body-size cap (2MiB)"),
    },
    {
      name: "hidden-404-handle-removed",
      plant: [
        {
          kind: "patch",
          path: "deploy/Caddyfile",
          find: "\t# Hidden paths answer 404 before any reverse proxy handle can shadow them.\n\thandle @hidden {\n\t\tcrowdsec\n\t\trespond 404\n\t}\n\n",
          replace: "",
        },
      ],
      expect: red("the hidden-path 404 handle is missing or shadowed by the catch-all"),
    },
    {
      name: "crowdsec-unscoped-rules",
      plant: [{ kind: "patchRegex", path: "deploy/docker-compose.yml", find: "crowdsecurity/appsec-virtual-patching", replace: "crowdsecurity/crs" }],
      expect: red("crowdsec uses the unscoped crowdsecurity/crs rule set"),
    },
    // ── Garage, Valkey, NATS contracts ──────────────────────────────────────────────────────────
    {
      name: "garage-legacy-replication-mode",
      plant: [{ kind: "patch", path: "deploy/garage/garage.toml", find: "replication_factor = 1", replace: "replication_mode = \"1\"" }],
      expect: red("garage.toml uses legacy replication_mode instead of replication_factor/consistency_mode"),
    },
    {
      name: "garage-web-root-domain-missing",
      plant: [{ kind: "patch", path: "deploy/garage/garage.toml", find: "[s3_web]\nbind_addr = \"[::]:3902\"\nroot_domain = \".web.cms-learn.internal\"\n", replace: "[s3_web]\nbind_addr = \"[::]:3902\"\n" }],
      expect: red("garage.toml [s3_web] is missing root_domain"),
    },
    {
      name: "garage-secret-not-bind-mounted",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - ./secrets/garage.rpc:/run/garage-secrets/rpc_secret:ro\n", replace: "      - ./secrets/garage.rpc:/tmp/garage.rpc:ro\n" }],
      expect: red("garage secrets are not bind-mounted from 0600 host files (rpc)"),
    },
    {
      name: "garage-healthcheck-uses-shell",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: '      test: ["CMD", "/garage", "-c", "/etc/garage/garage.toml", "status"]\n',
          replace: '      test: ["CMD-SHELL", "wget -q -O - http://127.0.0.1:3903/health >/dev/null 2>&1 || exit 1"]\n',
        },
      ],
      expect: red("garage healthcheck does not exec /garage status without a shell (the Garage image has no /bin/sh)"),
    },
    {
      name: "garage-user-not-1001",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: '    # The image has no USER; run as its own uid so 0600 secret files owned by 1001 are readable.\n    user: "1001:1001"\n', replace: "    # The image has no USER; run as its own uid so 0600 secret files owned by 1001 are readable.\n" }],
      expect: red("garage does not run as uid 1001:1001; its 0600 secret files are owned by that uid"),
    },
    {
      name: "valkey-entrypoint-caps-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "    # The image entrypoint runs as root, chowns data and drops with setpriv; cap_drop ALL needs these back.\n    cap_add:\n      - SETUID\n      - SETGID\n      - CHOWN\n    volumes:\n",
          replace: "    # The image entrypoint runs as root, chowns data and drops with setpriv; cap_drop ALL needs these back.\n    volumes:\n",
        },
      ],
      expect: red("valkey does not add back the capability its job needs: CHOWN"),
    },
    {
      name: "valkey-policy-not-allkeys-lfu",
      plant: [{ kind: "patch", path: "deploy/valkey/valkey.conf", find: "maxmemory-policy allkeys-lfu", replace: "maxmemory-policy noeviction" }],
      expect: red("valkey does not enforce maxmemory-policy allkeys-lfu"),
    },
    {
      name: "valkey-internal-maxmemory-not-below-container",
      plant: [{ kind: "patch", path: "deploy/valkey/valkey.conf", find: "maxmemory 384mb", replace: "maxmemory 1024mb" }],
      expect: red("valkey internal maxmemory is not below its container memory limit"),
    },
    {
      name: "valkey-password-in-argv",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    command: [\"valkey-server\", \"/etc/valkey/valkey.conf\"]\n", replace: "    command: [\"valkey-server\", \"/etc/valkey/valkey.conf\", \"--requirepass\", \"leak\"]\n" }],
      expect: red("valkey passes its password in argv"),
    },
    {
      name: "nats-file-store-smaller-than-streams",
      plant: [{ kind: "patch", path: "deploy/nats/nats.conf", find: "max_file_store: 8GB", replace: "max_file_store: 4GB" }],
      expect: red("nats max_file_store is smaller than the declared stream max_bytes total"),
    },
    {
      name: "nats-auth-include-path-wrong",
      plant: [{ kind: "patch", path: "deploy/nats/nats.conf", find: 'include "../../run/secrets/nats_auth_conf"', replace: 'include "/run/secrets/nats_auth_conf"' }],
      expect: red("nats does not load credentials from the mounted secret include"),
    },
    {
      name: "nats-stream-renamed",
      plant: [{ kind: "patch", path: "deploy/nats/streams.json", find: '"name": "CMS_DLQ"', replace: '"name": "CMS_DLQ_REMOVED"' }],
      expect: red("nats/streams.json does not declare the 7 JetStream streams"),
    },
    // ── WAL-G PITR, restic offsite, markers, restore drill ──────────────────────────────────────
    {
      name: "walg-private-key-in-environment",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: BACKUP_RESTIC_ENV,
          replace: "      WALG_PGP_PRIVATE_KEY: /run/secrets/walg_private_key\n      WALG_PGP_KEY_PATH: /run/secrets/walg_pg_public_key\n      RESTIC_REPOSITORY: ${RESTIC_REPOSITORY:?set RESTIC_REPOSITORY in .env}",
        },
      ],
      expect: red("production host carries a WAL-G private key (env WALG_PGP_PRIVATE_KEY)"),
    },
    {
      name: "archive-timeout-exceeds-rpo",
      plant: [{ kind: "patch", path: "deploy/postgres/postgresql.conf", find: "archive_timeout = 300", replace: "archive_timeout = 600" }],
      expect: red("archive_timeout is 600s; RPO <= 5 min requires <=300s"),
    },
    {
      name: "archive-command-not-wal-g",
      plant: [{ kind: "patch", path: "deploy/postgres/postgresql.conf", find: "archive_command = 'wal-g wal-push %p'", replace: "archive_command = 'true'" }],
      expect: red("PostgreSQL archive_command does not ship WAL through WAL-G"),
    },
    {
      name: "backup-pgdata-mismatch",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      POSTGRES_INITDB_ARGS: \"--auth-host=scram-sha-256\"\n      PGDATA: /var/lib/postgresql/data/pgdata\n",
          replace: "      POSTGRES_INITDB_ARGS: \"--auth-host=scram-sha-256\"\n      PGDATA: /var/lib/postgresql/data\n",
        },
      ],
      expect: red("backup PGDATA does not match the database PGDATA"),
    },
    {
      name: "walg-retention-defaults-wrong",
      plant: [{ kind: "patch", path: "deploy/backup/wal-g-basebackup.sh", find: 'PITR_RETENTION_DAYS="${PITR_RETENTION_DAYS:-30}"', replace: 'PITR_RETENTION_DAYS="${PITR_RETENTION_DAYS:-7}"' }],
      expect: red("WAL-G retention is not 30d PITR / 90d monthly"),
    },
    {
      name: "walg-retention-uses-backup-counts",
      plant: [{ kind: "patch", path: "deploy/backup/wal-g-basebackup.sh", find: 'wal-g delete before FIND_FULL "$PITR_CUTOFF" --confirm', replace: 'wal-g delete retain full "$PITR_RETENTION_DAYS" --confirm' }],
      expect: red("WAL-G retention uses backup counts instead of time-based delete before"),
    },
    {
      name: "restic-target-is-garage",
      plant: [
        {
          kind: "patch",
          path: "deploy/.env.example",
          find: "RESTIC_REPOSITORY=s3:https://offsite.example.com/cms-learn-garage",
          replace: "RESTIC_REPOSITORY=s3:https://garage:3900/cms-learn-garage",
        },
      ],
      expect: red("restic target is not distinct from the Garage cluster"),
    },
    {
      name: "restic-snapshot-omits-garage-meta",
      plant: [{ kind: "replaceAll", path: "deploy/backup/restic-garage.sh", find: '"$GARAGE_META_DIR"', replace: '"$GARAGE_DATA_DIR"', matches: 2 }],
      expect: red("Garage meta is not included in the restic snapshot"),
    },
    {
      name: "backup-does-not-mount-garage-meta",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - garage-meta:/var/lib/garage/meta:ro\n", replace: "" }],
      expect: red("backup does not mount garage-meta read-only for restic"),
    },
    {
      name: "restic-backup-runs-prune-on-production",
      plant: [{ kind: "append", path: "deploy/backup/restic-garage.sh", content: '\nrestic forget --keep-daily 1 --prune\n' }],
      expect: red("production restic backup runs forget/prune on the backup host"),
    },
    {
      name: "garage-snapshot-after-basebackup",
      plant: [{ kind: "patch", path: "deploy/backup/run.sh", find: '  if ! bash "${HERE}/restic-garage.sh"; then\n', replace: '  if false; then\n' }],
      expect: red("Garage snapshot must complete before the PostgreSQL base backup"),
    },
    {
      name: "backup-success-marker-not-written",
      plant: [{ kind: "replaceAll", path: "deploy/backup/run.sh", find: "last-success", replace: "last-ok", matches: 1 }],
      expect: red("backup run does not write the health success marker"),
    },
    {
      name: "backup-failure-marker-not-written",
      plant: [{ kind: "replaceAll", path: "deploy/backup/run.sh", find: "last-failure", replace: "last-failed", matches: 2 }],
      expect: red("backup run does not write the failure marker"),
    },
    {
      name: "backup-health-accepts-stale-marker",
      plant: [{ kind: "patch", path: "deploy/backup/health.sh", find: 'if [ "$age_hours" -ge "$MAX_AGE_HOURS" ]; then', replace: "if false; then" }],
      expect: red("backup health accepted a stale success marker"),
    },
    {
      name: "restore-drill-isolated-gate-defaults-on",
      plant: [{ kind: "patch", path: "deploy/backup/restore-drill.sh", find: '  [ "${RESTORE_DRILL_ISOLATED_HOST:-0}" = "1" ] \\', replace: '  [ "${RESTORE_DRILL_ISOLATED_HOST:-1}" = "1" ] \\' }],
      expect: red("restore drill refusal does not name the isolated verifier host"),
    },
    {
      name: "restore-drill-offline-key-gate-defaults-on",
      plant: [{ kind: "patch", path: "deploy/backup/restore-drill.sh", find: '  [ "${RESTORE_DRILL_UNLOCKED:-0}" = "1" ] \\', replace: '  [ "${RESTORE_DRILL_UNLOCKED:-1}" = "1" ] \\' }],
      expect: red("restore drill refusal does not name the operator-unlocked offline key"),
    },
    {
      name: "restore-drill-misses-a-logical-database",
      plant: [
        {
          kind: "patch",
          path: "deploy/backup/restore-drill.sh",
          find: "LOGICAL_DATABASES=(cms_auth cms_control cms_bank cms_classroom cms_submission cms_generator)",
          replace: "LOGICAL_DATABASES=(cms_auth cms_control cms_bank cms_classroom cms_submission)",
        },
      ],
      expect: red("restore drill does not check all six logical databases (missing cms_generator)"),
    },
    {
      name: "restore-drill-drops-audit-chain",
      plant: [{ kind: "replaceAll", path: "deploy/backup/restore-drill.sh", find: "audit.audit_log", replace: "audit.audit_history", matches: 4 }],
      expect: red("restore drill does not verify the audit hash chain"),
    },
    {
      name: "restore-drill-drops-source-hash-comparison",
      plant: [{ kind: "replaceAll", path: "deploy/backup/restore-drill.sh", find: "source_sha256", replace: "source_digest", matches: 3 }],
      expect: red("restore drill does not compare DB source_sha256 with Garage object hashes"),
    },
    {
      name: "restore-drill-drops-garage-meta",
      plant: [
        {
          kind: "patch",
          path: "deploy/backup/restore-drill.sh",
          find: "  [ -d \"$restored_meta\" ] || { echo \"restore drill FAILED: garage-meta tree missing from restore\" >&2; return 1; }\n",
          replace: "  true # garage-meta tree check removed\n",
        },
      ],
      expect: red("restore drill does not verify garage-meta"),
    },
    {
      name: "restore-drill-not-real-pitr",
      plant: [{ kind: "patch", path: "deploy/backup/restore-drill.sh", find: '  timeout "$RTO_DEADLINE_SECONDS" wal-g backup-fetch "$PGDATA" LATEST\n', replace: "" }],
      expect: red("restore drill does not perform a real PITR restore (backup-fetch + recovery target + WAL replay)"),
    },
    {
      name: "restore-drill-does-not-measure-rto",
      plant: [{ kind: "patch", path: "deploy/backup/restore-drill.sh", find: "replayed; RTO measured ${elapsed}s", replace: "replayed; elapsed ${elapsed}s" }],
      expect: red("restore drill does not measure RTO against the deadline"),
    },
    {
      name: "restore-drill-timer-not-weekly",
      plant: [{ kind: "patch", path: "deploy/backup/cms-restore-drill.timer", find: "OnCalendar=weekly", replace: "OnCalendar=daily" }],
      expect: red("restore drill has no weekly timer schedule"),
    },
    {
      name: "restore-drill-service-runs-root",
      plant: [{ kind: "patch", path: "deploy/backup/cms-restore-drill.service", find: "User=cms-drill", replace: "User=root" }],
      expect: red("restore drill service does not run as an unprivileged user with EnvironmentFile"),
    },
    // ── fresh-install bootstrap and shared WAL-G install routine ────────────────────────────────
    {
      name: "db-bootstrap-unmounts-roles-sql",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - ./postgres/roles.sql:/bootstrap/roles.sql:ro\n", replace: "" }],
      expect: red("db-bootstrap does not mount roles.sql and the service migrations"),
    },
    {
      name: "bootstrap-applies-down-migration",
      plant: [{ kind: "patch", path: "deploy/postgres/bootstrap.sh", find: "    /^-- migrate:down/ { in_up = 0; exit }\n", replace: "" }],
      expect: red("bootstrap applies the migrate:down section"),
    },
    {
      name: "bootstrap-drops-ledger",
      plant: [{ kind: "replaceAll", path: "deploy/postgres/bootstrap.sh", find: "schema_migrations", replace: "applied_versions", matches: 4 }],
      expect: red("bootstrap script has no migration ledger/idempotency"),
    },
    {
      name: "bootstrap-role-password-in-argv",
      plant: [
        {
          kind: "patch",
          path: "deploy/postgres/bootstrap.sh",
          find: '  printf "\\\\set %s_password \'%s\'\\n" "$role" "$(sql_escape "$password")" >> "$roles_stdin"\n',
          replace: '  args+=(-v "${role}_password=${password}")\n',
        },
      ],
      expect: red("bootstrap script does not pass roles.sql variables via stdin"),
    },
    {
      name: "walg-install-duplicated-in-dockerfiles",
      plant: [{ kind: "append", path: "deploy/backup/Dockerfile", content: "\nRUN curl -fsSL https://github.com/wal-g/wal-g/releases/download/v3.0.10/wal-g.tar.gz | tar -xz\n" }],
      expect: red("postgres and backup Dockerfiles duplicate the WAL-G download block"),
    },
    {
      name: "walg-install-skips-checksum",
      plant: [{ kind: "patch", path: "deploy/walg/install-walg.sh", find: 'echo "${WALG_SHA256}  ${SRC}" | sha256sum -c -\n', replace: 'echo "${WALG_SHA256}  ${SRC}"\n' }],
      expect: red("the shared WAL-G install routine does not verify the pinned checksum"),
    },
    // ── images, hardening, healthchecks, network isolation ─────────────────────────────────────
    {
      name: "image-not-pinned-by-digest",
      plant: [{ kind: "patchRegex", path: "deploy/docker-compose.yml", find: "(crowdsecurity/crowdsec:v1\\.8\\.2)@sha256:[0-9a-f]{64}", replace: "$1" }],
      expect: red("image for crowdsec is not pinned by digest"),
    },
    {
      name: "built-dockerfile-from-unpinned",
      plant: [
        {
          kind: "patch",
          path: "deploy/backup/Dockerfile",
          find: "FROM restic/restic:0.18.0@sha256:4cf4a61ef9786f4de53e9de8c8f5c040f33830eb0a10bf3d614410ee2fcb6120 AS restic",
          replace: "FROM restic/restic:0.18.0 AS restic",
        },
      ],
      expect: red("has an unpinned FROM line"),
    },
    {
      name: "read-only-rootfs-dropped",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: HARDENING_ANCHOR, replace: "x-hardening: &hardening\n  restart: unless-stopped\n  cap_drop: [ALL]\n" }],
      expect: red("does not set read_only: true"),
    },
    {
      name: "capabilities-not-dropped",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: HARDENING_ANCHOR, replace: "x-hardening: &hardening\n  restart: unless-stopped\n  read_only: true\n" }],
      expect: red("does not drop every capability (cap_drop: ALL)"),
    },
    {
      name: "no-new-privileges-dropped",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "  security_opt:\n    - no-new-privileges:true\n  logging:\n", replace: "  logging:\n" }],
      expect: red("does not set no-new-privileges:true"),
    },
    {
      name: "tmpfs-not-writable-by-service-user",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - /run/cmslearn:rw,noexec,nosuid,nodev,size=16m,mode=1777\n      - /run/garage-secrets:rw,noexec,nosuid,nodev,size=4m,mode=1777\n    networks: [internal, egress]\n",
          replace: "      - /run/cmslearn:rw,noexec,nosuid,nodev,size=16m,mode=0700\n      - /run/garage-secrets:rw,noexec,nosuid,nodev,size=4m,mode=1777\n    networks: [internal, egress]\n",
        },
      ],
      expect: red("backup tmpfs /run/cmslearn is not writable by the non-root service user"),
    },
    {
      name: "judge-cgroup-not-host",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    cgroup: host\n    security_opt:\n      - no-new-privileges:true\n      - seccomp:unconfined\n", replace: "    security_opt:\n      - no-new-privileges:true\n      - seccomp:unconfined\n" }],
      expect: red("judge does not set cgroup: host for nsjail accounting"),
    },
    {
      name: "judge-seccomp-not-unconfined",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - no-new-privileges:true\n      - seccomp:unconfined\n", replace: "      - no-new-privileges:true\n" }],
      expect: red("judge does not set seccomp:unconfined for nsjail clone flags"),
    },
    {
      name: "service-missing-healthcheck",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "    healthcheck:\n      test: [\"CMD-SHELL\", \"wget --spider -q http://127.0.0.1:2019/config/ || exit 1\"]\n      interval: 30s\n      timeout: 5s\n      retries: 3\n      start_period: 10s\n",
          replace: "",
        },
      ],
      expect: red("proxy has no healthcheck"),
    },
    {
      name: "dependency-waits-service-started",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      gateway: { condition: service_healthy }\n", replace: "      gateway: { condition: service_started }\n" }],
      expect: red("proxy depends on gateway with service_started even though gateway has a healthcheck"),
    },
    {
      name: "judge-can-reach-the-internet",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: JUDGE_NETWORKS, replace: JUDGE_NETWORKS.replace("networks: [internal]", "networks: [internal, egress]") }],
      expect: red("judge can reach the internet (its networks must be internal only)"),
    },
    {
      name: "gateway-holds-database-credentials",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_GATEWAY_ADMIN_ENDPOINT: https://control:8443\n", replace: "      CMS_GATEWAY_ADMIN_ENDPOINT: https://control:8443\n      DATABASE_URL: postgres://cms_auth_app@database:5432/cms_auth\n" }],
      expect: red("gateway holds database credentials"),
    },
    {
      name: "docker-socket-mounted",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - ./Caddyfile:/etc/caddy/Caddyfile:ro\n", replace: "      - ./Caddyfile:/etc/caddy/Caddyfile:ro\n      - /var/run/docker.sock:/var/run/docker.sock\n" }],
      expect: red("a service mounts docker.sock; zero docker.sock is the contract"),
    },
    {
      name: "proxy-port-not-published",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - \"80:8080\"\n", replace: "      - \"8080:8080\"\n" }],
      expect: red("proxy does not publish port 80"),
    },
    {
      name: "edge-exemptions-drop-bouncer",
      plant: [{ kind: "patch", path: "deploy/edge-exemptions.json", find: '"exempt_bouncer": true', replace: '"exempt_bouncer": false' }],
      expect: red("edge-exemptions.json must keep the bouncer on and AppSec off for exempt routes"),
    },
    // ── t12 repairs: Caddy token syntax, step-ca init/STEPPATH/issuer, obs-apm ClickHouse ───────
    {
      name: "caddy-invalid-crowdsec-token",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: "\t\tappsec_timeout 2s\n", replace: "\t\tappsec_max_timeout 2s\n" }],
      expect: red("Caddyfile uses an invalid crowdsec token: appsec_max_timeout"),
    },
    {
      name: "caddy-appsec-timeout-missing",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: "\t\tappsec_timeout 2s\n", replace: "" }],
      expect: red("Caddyfile does not set the AppSec timeout (appsec_timeout)"),
    },
    {
      name: "step-ca-provisioner-update-bad-flag",
      plant: [
        {
          kind: "patch",
          path: "deploy/step-ca/init.sh",
          find: 'step ca provisioner update "$PROVISIONER_NAME" \\\n  --ca-config "$CA_CONFIG" \\\n',
          replace: 'step ca provisioner update "$PROVISIONER_NAME" \\\n  --ca-config "$CA_CONFIG" \\\n  --provisioner-password-file "$PROVISIONER_PASSWORD_FILE" \\\n',
        },
      ],
      expect: red("step-ca bootstrap uses a nonexistent provisioner update flag"),
    },
    {
      name: "step-ca-provisioner-update-no-ca-config",
      plant: [{ kind: "patch", path: "deploy/step-ca/init.sh", find: '  --ca-config "$CA_CONFIG" \\\n', replace: "  --ca-config /tmp/ca.json \\\n" }],
      expect: red("step-ca bootstrap does not pass --ca-config to provisioner update"),
    },
    {
      name: "step-ca-volume-not-at-home-step",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - step-ca-data:/home/step\n      - ./step-ca/init.sh:/usr/local/bin/step-ca-init.sh:ro\n", replace: "      - step-ca-data:/var/lib/step\n      - ./step-ca/init.sh:/usr/local/bin/step-ca-init.sh:ro\n" }],
      expect: red("step-ca data volume is not mounted at /home/step for USER step"),
    },
    {
      name: "step-ca-steppath-mismatch",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      STEPPATH: /home/step\n", replace: "      STEPPATH: /var/lib/step\n" }],
      expect: red("step-ca STEPPATH does not match the image's /home/step working directory"),
    },
    {
      name: "step-ca-health-root-path-wrong",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: '"--root", "/home/step/certs/root_ca.crt"', replace: '"--root", "/var/lib/step/certs/root_ca.crt"' }],
      expect: red("step-ca healthcheck does not use the /home/step root certificate path"),
    },
    {
      name: "issue-certs-masks-issuance-failure",
      plant: [{ kind: "patch", path: "deploy/step-ca/issue-certs.sh", find: '    issue_one "$service"\n', replace: '    issue_one "$service" || printf \'issuance failed\\n\'\n' }],
      expect: red("issue-certs.sh masks issuance failures instead of aborting"),
    },
    {
      name: "issue-certs-does-not-chown",
      plant: [{ kind: "patch", path: "deploy/step-ca/issue-certs.sh", find: '  chown -R "${SERVICE_UID}:${SERVICE_GID}" "$dir"\n', replace: "" }],
      expect: red("issue-certs.sh does not chown leaf certificates to the service uid"),
    },
    {
      name: "issue-certs-wrong-ca-home",
      plant: [{ kind: "append", path: "deploy/step-ca/issue-certs.sh", content: "\n# legacy home /var/lib/step\n" }],
      expect: red("issue-certs.sh uses the wrong step-ca home path"),
    },
    {
      name: "step-ca-issuer-missing-chown-capability",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    cap_add:\n      - CHOWN\n      - DAC_OVERRIDE\n      - FOWNER\n    environment:\n      STEP_CA_URL: https://step-ca:9000\n", replace: "    environment:\n      STEP_CA_URL: https://step-ca:9000\n" }],
      expect: red("step-ca-issuer does not add back the capability its job needs: CHOWN"),
    },
    {
      name: "step-ca-issuer-extra-capability",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    cap_add:\n      - CHOWN\n      - DAC_OVERRIDE\n      - FOWNER\n    environment:\n      STEP_CA_URL: https://step-ca:9000\n", replace: "    cap_add:\n      - CHOWN\n      - DAC_OVERRIDE\n      - FOWNER\n      - SYS_ADMIN\n    environment:\n      STEP_CA_URL: https://step-ca:9000\n" }],
      expect: red("step-ca-issuer adds back unexpected capability: SYS_ADMIN"),
    },
    {
      name: "step-ca-issuer-missing-dac-override-capability",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    cap_add:\n      - CHOWN\n      - DAC_OVERRIDE\n      - FOWNER\n", replace: "    cap_add:\n      - CHOWN\n      - FOWNER\n" }],
      expect: red("step-ca-issuer does not add back the capability its job needs: DAC_OVERRIDE"),
    },
    {
      name: "obs-apm-traces-not-exported-to-clickhouse",
      plant: [{ kind: "replaceAll", path: "deploy/obs-apm/signoz-otel-collector.yaml", find: "clickhouse:9000", replace: "clickhouse:9999", matches: 3 }],
      expect: red("obs-apm collector does not export traces to ClickHouse (clickhousetraces)"),
    },
    {
      name: "obs-apm-collector-missing-clickhouse-credentials",
      plant: [{ kind: "replaceAll", path: "deploy/obs-apm/signoz-otel-collector.yaml", find: "${env:CLICKHOUSE_PASSWORD}", replace: "static-password", matches: 3 }],
      expect: red("obs-apm collector is missing ClickHouse credentials"),
    },
    {
      name: "obs-apm-signoz-not-wired-to-clickhouse",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      SIGNOZ_TELEMETRYSTORE_PROVIDER: clickhouse\n", replace: "      SIGNOZ_TELEMETRYSTORE_PROVIDER: postgres\n" }],
      expect: red("obs-apm SigNoz is not wired to ClickHouse (SIGNOZ_TELEMETRYSTORE_CLICKHOUSE_DSN)"),
    },
    {
      name: "obs-apm-schema-migrator-not-wired",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "exec /signoz-schema-migrator sync --dsn", replace: "exec /signoz-schema-migrator migrate --dsn" }],
      expect: red("obs-apm schema migrations are not wired (signoz-schema-migrator)"),
    },
    {
      name: "signoz-does-not-wait-for-schema-migrations",
      plant: [{ kind: "replaceAll", path: "deploy/docker-compose.yml", find: "signoz-schema-migrator: { condition: service_completed_successfully }", replace: "signoz-schema-migrator: { condition: service_started }", matches: 3 }],
      expect: red("signoz does not wait for schema migrations"),
    },
    {
      name: "retention-verification-removed",
      plant: [{ kind: "replaceAll", path: "deploy/obs-apm/apply-retention.sh", find: "system.tables", replace: "system.parts", matches: 4 }],
      expect: red("signoz-retention does not verify system.tables TTL after applying retention.sql"),
    },
    {
      name: "retention-accepts-wrong-ttl",
      plant: [
        {
          kind: "patch",
          path: "deploy/obs-apm/apply-retention.sh",
          find: '  if ! printf \'%s\' "$ddl" | grep -Eq "TTL .*INTERVAL ${days} DAY|TTL .*toIntervalDay\\(${days}\\)"; then\n',
          replace: "  if false; then\n",
        },
      ],
      expect: red("retention verification accepted a missing TTL"),
    },
    // ── t12 repairs: backup meta snapshot, retention flags, drill env, healthchecks ─────────────
    {
      name: "garage-meta-copied-live",
      plant: [{ kind: "replaceAll", path: "deploy/backup/restic-garage.sh", find: "meta snapshot", replace: "meta copy", matches: 2 }],
      expect: red("Garage metadata is copied live without a consistent meta snapshot"),
    },
    {
      name: "backup-dockerfile-missing-garage-cli",
      plant: [{ kind: "patch", path: "deploy/backup/Dockerfile", find: "COPY --from=garage /garage /usr/local/bin/garage\n", replace: "COPY --from=garage /bin/true /usr/local/bin/garage\n" }],
      expect: red("backup does not wire the garage CLI for a consistent meta snapshot"),
    },
    {
      name: "backup-compose-missing-garage-config",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - garage-meta:/var/lib/garage/meta:ro\n      - garage-snapshots:/var/lib/garage/snapshots:ro\n      - ./garage/garage.toml:/etc/garage/garage.toml:ro\n", replace: "      - garage-meta:/var/lib/garage/meta:ro\n      - garage-snapshots:/var/lib/garage/snapshots:ro\n" }],
      expect: red("backup does not wire the garage CLI for a consistent meta snapshot"),
    },
    {
      name: "backup-compose-missing-garage-secret",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - garage_rpc_secret\n      - garage_admin_token\n", replace: "      - garage_admin_token\n" }],
      expect: red("backup does not wire the garage CLI for a consistent meta snapshot"),
    },
    {
      name: "walg-delete-before-without-find-full",
      plant: [{ kind: "replaceAll", path: "deploy/backup/wal-g-basebackup.sh", find: "delete before FIND_FULL", replace: "delete before", matches: 2 }],
      expect: red("WAL-G delete before does not use FIND_FULL"),
    },
    {
      name: "walg-monthly-day-one-only",
      plant: [{ kind: "patch", path: "deploy/backup/wal-g-basebackup.sh", find: '  if [ "${RUN_MONTHLY:-0}" = "1" ]; then\n', replace: '  if [ "$(date -u +%d)" = "01" ]; then\n' }],
      expect: red("monthly WAL-G archive only runs on day 01 and can skip a month"),
    },
    {
      name: "backup-monthly-marker-missing",
      plant: [{ kind: "replaceAll", path: "deploy/backup/run.sh", find: "last-monthly", replace: "last-month", matches: 1 }],
      expect: red("monthly archive detection does not use the last-monthly marker"),
    },
    {
      name: "backup-lock-held-across-sleep",
      plant: [{ kind: "patch", path: "deploy/backup/run.sh", find: '  ) 9>"$LOCK_FILE"\n', replace: "  )\n" }],
      expect: red("backup holds the single-flight lock across idle sleep"),
    },
    {
      name: "backup-oneshot-skips-when-locked",
      plant: [{ kind: "patch", path: "deploy/backup/run.sh", find: "  if take_backup 1; then\n", replace: "  if take_backup; then\n" }],
      expect: red("backup one-shot mode silently skips when the lock is held"),
    },
    {
      name: "restore-drill-cleanup-keeps-garage-restore",
      plant: [{ kind: "patch", path: "deploy/backup/restore-drill.sh", find: '    *) rm -rf "$GARAGE_RESTORE_DIR" ;;\n', replace: "    *) true ;;\n" }],
      expect: red("restore drill cleanup does not remove GARAGE_RESTORE_DIR"),
    },
    {
      name: "restore-drill-preflight-env-check-removed",
      plant: [{ kind: "replaceAll", path: "deploy/backup/restore-drill.sh", find: "require_drill_env", replace: "require_env", matches: 3 }],
      expect: red("restore drill preflight does not check its required environment"),
    },
    {
      name: "restore-drill-preflight-does-not-name-walg-prefix",
      plant: [{ kind: "patch", path: "deploy/backup/restore-drill.sh", find: '  : "${WALG_S3_PREFIX:?restore drill refused: WALG_S3_PREFIX is required}"\n', replace: '  : "${WALG_S3_PREFIX:-}"\n' }],
      expect: red("restore drill preflight refusal does not name WALG_S3_PREFIX"),
    },
    {
      name: "restore-drill-service-hardcodes-unlocked",
      plant: [{ kind: "append", path: "deploy/backup/cms-restore-drill.service", content: "Environment=RESTORE_DRILL_UNLOCKED=1\n" }],
      expect: red("restore drill service hardcodes RESTORE_DRILL_UNLOCKED=1"),
    },
    {
      name: "bootstrap-skips-role-check",
      plant: [{ kind: "patch", path: "deploy/postgres/bootstrap.sh", find: "partial role set", replace: "incomplete roles" }],
      expect: red("bootstrap script does not check all roles before applying roles.sql"),
    },
    {
      name: "judge-missing-healthcheck",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: '    healthcheck:\n      test: ["CMD-SHELL", "test -f /run/cmslearn/judge-ready"]\n      interval: 30s\n      timeout: 5s\n      retries: 3\n      start_period: 20s\n',
          replace: "",
        },
      ],
      expect: red("judge has no healthcheck"),
    },
    {
      name: "judge-missing-setfcap-capability",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - NET_ADMIN\n      # nsjail writes uid_map via unshare -Ur; root under cap_drop ALL needs SETFCAP.\n      - SETFCAP\n",
          replace: "      - NET_ADMIN\n      # nsjail writes uid_map via unshare -Ur; root under cap_drop ALL needs SETFCAP.\n",
        },
      ],
      expect: red("judge does not add back the capability its job needs: SETFCAP"),
    },
    // ── t17 repairs: fail-closed Caddy and writable Garage metadata snapshot path ───────────────
    {
      name: "garage-snapshots-dir-not-configured",
      plant: [{ kind: "patch", path: "deploy/garage/garage.toml", find: 'metadata_snapshots_dir = "/var/lib/garage/snapshots"\n', replace: "" }],
      expect: red("garage.toml does not set metadata_snapshots_dir to a writable path"),
    },
    {
      name: "garage-snapshots-volume-read-only-for-garage",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - garage-snapshots:/var/lib/garage/snapshots\n", replace: "      - garage-snapshots:/var/lib/garage/snapshots:ro\n" }],
      expect: red("garage snapshot directory is not on a writable volume for garage"),
    },
    {
      name: "backup-mounts-garage-snapshots-writable",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - garage-snapshots:/var/lib/garage/snapshots:ro\n", replace: "      - garage-snapshots:/var/lib/garage/snapshots\n" }],
      expect: red("backup does not mount the garage snapshot directory read-only"),
    },
    {
      name: "backup-missing-garage-snapshots-env",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      GARAGE_SNAPSHOTS_DIR: /var/lib/garage/snapshots\n", replace: "" }],
      expect: red("backup does not configure GARAGE_SNAPSHOTS_DIR"),
    },
    {
      name: "restic-omits-garage-snapshots-dir",
      plant: [{ kind: "replaceAll", path: "deploy/backup/restic-garage.sh", find: '"$GARAGE_SNAPSHOTS_DIR"', replace: '"$GARAGE_DATA_DIR"', matches: 2 }],
      expect: red("Garage meta snapshot directory is not included in the restic snapshot"),
    },
    {
      name: "restore-drill-does-not-verify-garage-snapshots",
      plant: [{ kind: "replaceAll", path: "deploy/backup/restore-drill.sh", find: '-d "$restored_snapshots"', replace: '-d "$restored_data"', matches: 1 }],
      expect: red("restore drill does not verify the garage snapshot directory"),
    },
    // ── Wave 7 gRPC service contract: assertion issuer, endpoints, key material and role secrets ─
    {
      name: "wave7-assertion-issuer-changed",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "  CMS_ASSERTION_ISSUER: cms-auth\n", replace: "  CMS_ASSERTION_ISSUER: cms-issuer\n" }],
      expect: red("auth does not set CMS_ASSERTION_ISSUER=cms-auth"),
    },
    {
      name: "wave7-submission-bank-endpoint-missing",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_BANK_ENDPOINT: https://bank:8443\n", replace: "" }],
      expect: red("submission does not set CMS_BANK_ENDPOINT to https://bank:8443"),
    },
    {
      name: "wave7-control-audit-dsn-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_CONTROL_AUDIT_DATABASE_URL: postgres://cms_control_audit_writer@database:5432/cms_control\n",
          replace: "",
        },
      ],
      expect: red("control does not set CMS_CONTROL_AUDIT_DATABASE_URL to the audit writer role"),
    },
    {
      name: "wave7-auth-seal-key-secret-unmounted",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - { source: auth_db_password, target: db_password }\n      - { source: seal_master_key, target: seal_master_key }\n",
          replace: "      - { source: auth_db_password, target: db_password }\n",
        },
      ],
      expect: red("auth does not mount the seal_master_key secret"),
    },
    {
      name: "wave7-control-checkpoint-key-path-changed",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE: /run/secrets/audit_checkpoint_signing_key\n",
          replace: "      CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE: /run/secrets/other_key\n",
        },
      ],
      expect: red("control does not mount the audit checkpoint signing key at /run/secrets/audit_checkpoint_signing_key"),
    },
    {
      name: "wave7-control-checkpoint-key-secret-unmounted",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - { source: audit_checkpoint_signing_key, target: audit_checkpoint_signing_key }\n",
          replace: "",
        },
      ],
      expect: red("control does not mount the audit_checkpoint_signing_key secret"),
    },
    {
      name: "wave7-auth-webauthn-origin-not-https",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_AUTH_WEBAUTHN_ORIGIN: https://${DOMAIN:?set DOMAIN in .env}\n",
          replace: "      CMS_AUTH_WEBAUTHN_ORIGIN: http://${DOMAIN:?set DOMAIN in .env}\n",
        },
      ],
      expect: red("auth does not set CMS_AUTH_WEBAUTHN_ORIGIN to an https origin"),
    },
    {
      name: "wave7-auth-signing-kid-changed",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_AUTH_SIGNING_KID: ${AUTH_SIGNING_KID:-cms-auth-k1}\n",
          replace: "      CMS_AUTH_SIGNING_KID: other-kid\n",
        },
      ],
      expect: red("auth does not set CMS_AUTH_SIGNING_KID to the configured signing kid"),
    },
    {
      name: "wave7-auth-db-max-connections-reduced",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_AUTH_DB_MAX_CONNECTIONS: ${AUTH_DB_MAX_CONNECTIONS:-20}\n",
          replace: "      CMS_AUTH_DB_MAX_CONNECTIONS: \"10\"\n",
        },
      ],
      expect: red("auth does not set CMS_AUTH_DB_MAX_CONNECTIONS=20"),
    },
    {
      name: "wave7-submission-s3-secret-missing",
      plant: [
        {
          kind: "replaceAll",
          path: "deploy/docker-compose.yml",
          find: "      AWS_SECRET_ACCESS_KEY: ${GARAGE_SECRET_ACCESS_KEY:?set GARAGE_SECRET_ACCESS_KEY in .env}\n",
          replace: "",
          matches: 6,
        },
      ],
      expect: red("submission does not set AWS_SECRET_ACCESS_KEY"),
    },
    {
      name: "wave7-env-example-max-connections-missing",
      plant: [{ kind: "patch", path: "deploy/.env.example", find: "AUTH_DB_MAX_CONNECTIONS=20\n", replace: "" }],
      expect: red("deploy/.env.example does not set AUTH_DB_MAX_CONNECTIONS=20"),
    },
    {
      name: "wave7-readme-control-pgpass-line-undocumented",
      plant: [
        {
          kind: "patch",
          path: "deploy/README.md",
          find: "control.pgpass carries both cms_control_app and cms_control_audit_writer lines",
          replace: "control.pgpass carries only cms_control_app",
        },
      ],
      expect: red("README.md does not document the control.pgpass audit-writer line"),
    },
    {
      name: "wave7-gateway-submission-endpoint-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_GATEWAY_SUBMISSION_ENDPOINT: https://submission:8443\n",
          replace: "",
        },
      ],
      expect: red("gateway does not set CMS_GATEWAY_SUBMISSION_ENDPOINT to https://submission:8443"),
    },
    {
      name: "wave7-gateway-io-threads-changed",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_GATEWAY_IO_THREADS: \"2\"\n", replace: "      CMS_GATEWAY_IO_THREADS: \"4\"\n" }],
      expect: red("gateway does not set CMS_GATEWAY_IO_THREADS=2"),
    },
    {
      name: "wave7-gateway-workers-changed",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_GATEWAY_WORKERS: \"8\"\n", replace: "      CMS_GATEWAY_WORKERS: \"4\"\n" }],
      expect: red("gateway does not set CMS_GATEWAY_WORKERS=8"),
    },
    {
      name: "wave7-seal-master-key-declaration-changed",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "  seal_master_key: { file: ./secrets/seal_master_key }\n",
          replace: "  seal_master_key: { file: ./secrets/seal_master_key_other }\n",
        },
      ],
      expect: red("docker-compose.yml does not declare seal_master_key from ./secrets/seal_master_key"),
    },
    // ── Wave 17 runtime contract: canonical endpoints, judge NATS mode, generator env/health ─────
    {
      name: "w17-control-endpoint-not-canonical-https",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_AUTH_ENDPOINT: https://auth:8443\n      CMS_ADMIN_SOCKET: /run/cmslearn/admin.sock\n",
          replace: "      CMS_AUTH_ENDPOINT: auth:8443\n      CMS_ADMIN_SOCKET: /run/cmslearn/admin.sock\n",
        },
      ],
      expect: red("control does not set CMS_AUTH_ENDPOINT to https://auth:8443"),
    },
    {
      name: "w17-classroom-submission-endpoint-not-canonical-https",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_SUBMISSION_ENDPOINT: https://submission:8443\n",
          replace: "      CMS_SUBMISSION_ENDPOINT: submission:8443\n",
        },
      ],
      expect: red("classroom does not set CMS_SUBMISSION_ENDPOINT to https://submission:8443"),
    },
    {
      name: "w17-generator-endpoint-not-canonical-https",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMSLEARN_CONTROL_ENDPOINT: https://control:8443\n",
          replace: "      CMSLEARN_CONTROL_ENDPOINT: control:8443\n",
        },
      ],
      expect: red("generator does not set CMSLEARN_CONTROL_ENDPOINT to https://control:8443"),
    },
    {
      name: "w17-shared-env-valkey-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "  CMS_NATS_URL: nats://nats:4222\n  CMS_VALKEY_URL: redis://valkey:6379\n",
          replace: "  CMS_NATS_URL: nats://nats:4222\n",
        },
      ],
      expect: red("auth does not set CMS_VALKEY_URL=redis://valkey:6379"),
    },
    {
      name: "w17-submission-nats-url-not-explicit",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      PGPASSFILE: /run/cmslearn/db.pgpass\n      CMS_NATS_URL: nats://nats:4222\n      CMS_GRPC_LISTEN_ADDR: 0.0.0.0:8443\n",
          replace: "      PGPASSFILE: /run/cmslearn/db.pgpass\n      CMS_GRPC_LISTEN_ADDR: 0.0.0.0:8443\n",
        },
      ],
      expect: red("submission does not set CMS_NATS_URL explicitly in its own environment block"),
    },
    {
      name: "w17-judge-nats-url-not-explicit",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMS_MTLS_IDENTITY: cms-judge\n      CMS_NATS_URL: nats://nats:4222\n      CMS_S3_ENDPOINT: http://garage:3900\n",
          replace: "      CMS_MTLS_IDENTITY: cms-judge\n      CMS_S3_ENDPOINT: http://garage:3900\n",
        },
      ],
      expect: red("judge does not set CMS_NATS_URL explicitly in its own environment block"),
    },
    {
      name: "w17-judge-command-not-nats-mode",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: '    command: ["--mode", "nats"]\n', replace: '    command: ["--mode", "file"]\n' }],
      expect: red("judge does not run in NATS production mode (command --mode nats)"),
    },
    {
      name: "w17-judge-nsjail-path-missing",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_JUDGE_NSJAIL_PATH: /usr/sbin/nsjail\n", replace: "" }],
      expect: red("judge does not set CMS_JUDGE_NSJAIL_PATH=/usr/sbin/nsjail"),
    },
    {
      name: "w17-judge-cgroup-root-missing",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_JUDGE_CGROUP_ROOT: /sys/fs/cgroup\n", replace: "" }],
      expect: red("judge does not set CMS_JUDGE_CGROUP_ROOT=/sys/fs/cgroup"),
    },
    {
      name: "w17-judge-ack-wait-not-180s",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: '      CMS_JUDGE_ACK_WAIT_MS: "180000"\n', replace: '      CMS_JUDGE_ACK_WAIT_MS: "60000"\n' }],
      expect: red("judge does not set CMS_JUDGE_ACK_WAIT_MS=180000"),
    },
    {
      name: "w17-judge-s3-region-missing",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_S3_REGION: us-east-1\n", replace: "" }],
      expect: red("judge does not set CMS_S3_REGION=us-east-1"),
    },
    {
      name: "w17-judge-keeps-isolate-tmpfs",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - /tmp:rw,exec,nosuid,nodev,size=64m,mode=1777\n    networks: [internal]\n",
          replace:
            "      - /var/lib/isolate:rw,exec,nosuid,nodev,size=512m\n      - /tmp:rw,exec,nosuid,nodev,size=64m,mode=1777\n    networks: [internal]\n",
        },
      ],
      expect: red("judge still mounts the retired isolate tmpfs paths"),
    },
    {
      name: "w17-judge-tmpfs-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - /tmp:rw,exec,nosuid,nodev,size=64m,mode=1777\n    networks: [internal]\n",
          replace: "    networks: [internal]\n",
        },
      ],
      expect: red("judge has no writable /tmp tmpfs for nsjail"),
    },
    {
      name: "w17-judge-healthcheck-old-process-probe",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: '      test: ["CMD-SHELL", "test -f /run/cmslearn/judge-ready"]\n',
          replace: '      test: ["CMD-SHELL", "pgrep -f /usr/local/bin/cms_judge >/dev/null"]\n',
        },
      ],
      expect: red("judge healthcheck does not probe the ready marker /run/cmslearn/judge-ready"),
    },
    {
      name: "w17-generator-seal-key-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMSLEARN_SEAL_KEY: ${GENERATOR_SEAL_KEY:?set GENERATOR_SEAL_KEY (32 raw bytes) in .env}\n",
          replace: "",
        },
      ],
      expect: red("generator does not set CMSLEARN_SEAL_KEY"),
    },
    {
      name: "w17-generator-commit-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMSLEARN_COMMIT: ${GENERATOR_COMMIT:?set GENERATOR_COMMIT in .env}\n",
          replace: "",
        },
      ],
      expect: red("generator does not set CMSLEARN_COMMIT"),
    },
    {
      name: "w17-generator-database-url-mismatch",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMSLEARN_DATABASE_URL: postgres://cms_generator_app@database:5432/cms_generator\n",
          replace: "      CMSLEARN_DATABASE_URL: postgres://cms_generator_app@database:5432/cms_other\n",
        },
      ],
      expect: red("generator CMSLEARN_DATABASE_URL does not equal DATABASE_URL"),
    },
    {
      name: "w17-generator-worker-path-changed",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMSLEARN_GENERATOR_WORKER: /usr/local/bin/cms_generate\n",
          replace: "      CMSLEARN_GENERATOR_WORKER: /usr/local/bin/cms_generator\n",
        },
      ],
      expect: red("generator does not set CMSLEARN_GENERATOR_WORKER=/usr/local/bin/cms_generate"),
    },
    {
      name: "w17-generator-ready-file-changed",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMSLEARN_GENERATOR_READY_FILE: /run/cmslearn/generator-ready\n",
          replace: "      CMSLEARN_GENERATOR_READY_FILE: /run/cmslearn/ready\n",
        },
      ],
      expect: red("generator does not set CMSLEARN_GENERATOR_READY_FILE=/run/cmslearn/generator-ready"),
    },
    {
      name: "w17-generator-healthcheck-tcp-probe",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: '      test: ["CMD-SHELL", "test -f /run/cmslearn/generator-ready"]\n',
          replace: '      test: ["CMD-SHELL", "bash -c \'exec 3<>/dev/tcp/127.0.0.1/8443\'"]\n',
        },
      ],
      expect: red("generator healthcheck does not probe the ready marker /run/cmslearn/generator-ready"),
    },
    {
      name: "w17-generator-tmpfs-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - /tmp:rw,exec,nosuid,nodev,size=64m,mode=1777\n    networks: [internal, egress]\n",
          replace: "    networks: [internal, egress]\n",
        },
      ],
      expect: red("generator has no writable /tmp tmpfs for the worker sandbox"),
    },
    {
      name: "w17-generator-missing-control-dependency",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      control: { condition: service_healthy }\n      step-ca-issuer: { condition: service_healthy }\n      <<: *guard-dep\n\nvolumes:\n",
          replace: "      step-ca-issuer: { condition: service_healthy }\n      <<: *guard-dep\n\nvolumes:\n",
        },
      ],
      expect: red("generator does not depend on control healthy"),
    },
    {
      name: "w17-generator-missing-garage-dependency",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      database: { condition: service_healthy }\n      nats: { condition: service_healthy }\n      garage: { condition: service_healthy }\n      auth: { condition: service_healthy }\n      bank: { condition: service_healthy }\n      control: { condition: service_healthy }\n",
          replace: "      database: { condition: service_healthy }\n      nats: { condition: service_healthy }\n      auth: { condition: service_healthy }\n      bank: { condition: service_healthy }\n      control: { condition: service_healthy }\n",
        },
      ],
      expect: red("generator does not depend on garage healthy"),
    },
    {
      name: "w17-submission-missing-garage-dependency",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      database: { condition: service_healthy }\n      nats: { condition: service_healthy }\n      garage: { condition: service_healthy }\n      auth: { condition: service_healthy }\n      step-ca-issuer: { condition: service_healthy }\n      <<: *guard-dep\n\n  judge:\n",
          replace: "      database: { condition: service_healthy }\n      nats: { condition: service_healthy }\n      auth: { condition: service_healthy }\n      step-ca-issuer: { condition: service_healthy }\n      <<: *guard-dep\n\n  judge:\n",
        },
      ],
      expect: red("submission does not depend on garage healthy"),
    },
    {
      name: "w17-control-missing-auth-dependency",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      database: { condition: service_healthy }\n      valkey: { condition: service_healthy }\n      step-ca-issuer: { condition: service_healthy }\n      auth: { condition: service_healthy }\n      <<: *guard-dep\n\n  bank:\n",
          replace: "      database: { condition: service_healthy }\n      valkey: { condition: service_healthy }\n      step-ca-issuer: { condition: service_healthy }\n      <<: *guard-dep\n\n  bank:\n",
        },
      ],
      expect: red("control does not depend on auth healthy"),
    },
    {
      name: "w17-generator-s3-endpoint-wrong",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      CMSLEARN_S3_ENDPOINT: http://garage:3900\n",
          replace: "      CMSLEARN_S3_ENDPOINT: https://garage:3900\n",
        },
      ],
      expect: red("generator does not point at Garage S3 (CMSLEARN_S3_ENDPOINT=http://garage:3900)"),
    },
    {
      name: "w17-env-example-generator-seal-key-missing",
      plant: [{ kind: "patch", path: "deploy/.env.example", find: "GENERATOR_SEAL_KEY=\n", replace: "GENERATOR_SEAL_KEY=operator-fills-this-value\n" }],
      expect: red("deploy/.env.example does not declare GENERATOR_SEAL_KEY"),
    },
    {
      name: "w17-readme-generator-env-undocumented",
      plant: [
        {
          kind: "patch",
          path: "deploy/README.md",
          find: "`GENERATOR_COMMIT` and `GENERATOR_SEAL_KEY`",
          replace: "The generator commit and seal key",
        },
      ],
      expect: red("README.md does not document the generator .env keys (GENERATOR_COMMIT and GENERATOR_SEAL_KEY)"),
    },
    {
      name: "w17-readme-judge-ready-undocumented",
      plant: [
        {
          kind: "patch",
          path: "deploy/README.md",
          find: "CMS_JUDGE_READY_FILE=/run/cmslearn/judge-ready",
          replace: "CMS_JUDGE_READY_FILE is not documented",
        },
      ],
      expect: red("README.md does not document the judge ready marker"),
    },
    // ── Wave 17b runtime fixes: AppArmor, tmpfs ownership, CrowdSec hub, secret readers ─────────
    {
      name: "judge-apparmor-not-unconfined",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - apparmor=unconfined\n", replace: "" }],
      expect: red("judge does not set apparmor=unconfined for nsjail MS_PRIVATE mounts"),
    },
    {
      name: "control-tmpfs-not-owned-by-10001",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - /run/cmslearn:rw,noexec,nosuid,nodev,size=16m,uid=10001,gid=10001,mode=0750\n", replace: "      - /run/cmslearn:rw,noexec,nosuid,nodev,size=16m,mode=1777\n" }],
      expect: red("control tmpfs /run/cmslearn is not owned by 10001:10001 with mode 0750"),
    },
    {
      name: "db-bootstrap-tmpfs-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - /run/cmslearn:rw,noexec,nosuid,nodev,size=16m,mode=1777\n      - /tmp:rw,noexec,nosuid,nodev,size=64m,mode=1777\n    networks: [internal]\n",
          replace: "      - /run/cmslearn:rw,noexec,nosuid,nodev,size=16m,mode=1777\n    networks: [internal]\n",
        },
      ],
      expect: red("db-bootstrap has no /tmp tmpfs for mktemp under read_only"),
    },
    {
      name: "proxy-tmpfs-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - /run:rw,noexec,nosuid,nodev,size=64m\n      - /tmp:rw,noexec,nosuid,nodev,size=16m,mode=1777\n    networks: [edge]\n",
          replace: "      - /run:rw,noexec,nosuid,nodev,size=64m\n    networks: [edge]\n",
        },
      ],
      expect: red("proxy has no /tmp tmpfs for the internal CA truststore install"),
    },
    {
      name: "crowdsec-tmpfs-missing",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - /run:rw,noexec,nosuid,nodev,size=64m\n      - /tmp:rw,noexec,nosuid,nodev,size=64m,mode=1777\n    networks: [edge]\n",
          replace: "      - /run:rw,noexec,nosuid,nodev,size=64m\n    networks: [edge]\n",
        },
      ],
      expect: red("crowdsec has no /tmp tmpfs"),
    },
    {
      name: "crowdsec-missing-appsec-collection",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      COLLECTIONS: crowdsecurity/caddy crowdsecurity/appsec-virtual-patching\n", replace: "      COLLECTIONS: crowdsecurity/caddy\n" }],
      expect: red("crowdsec collections do not install crowdsecurity/appsec-virtual-patching"),
    },
    {
      name: "crowdsec-appsec-rules-not-empty",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: '      APPSEC_RULES: ""\n', replace: "      APPSEC_RULES: crowdsecurity/appsec-virtual-patching\n" }],
      expect: red("crowdsec APPSEC_RULES must be empty; appsec-virtual-patching is installed as a collection"),
    },
    {
      name: "crowdsec-hub-upgrade-not-skipped",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: '      NO_HUB_UPGRADE: "true"\n', replace: '      NO_HUB_UPGRADE: "false"\n' }],
      expect: red("crowdsec does not skip hub upgrade over read-only /staging symlinks (NO_HUB_UPGRADE=true)"),
    },
    {
      name: "crowdsec-appsec-config-missing-base-rules",
      plant: [{ kind: "patch", path: "deploy/crowdsec/appsec-config.yaml", find: "  - crowdsecurity/base-config\n", replace: "  - crowdsecurity/other-config\n" }],
      expect: red("crowdsec/appsec-config.yaml does not load crowdsecurity/base-config and crowdsecurity/vpatch-* in-band"),
    },
  ],
};
