import type { FalsifyCase, Gate } from "../contract.ts";

const red = (message: string): FalsifyCase["expect"] => ({ status: "non-zero", message, messageMatch: "case-insensitive" });

const HARDENING_ANCHOR = "x-hardening: &hardening\n  restart: unless-stopped\n  read_only: true\n  cap_drop: [ALL]\n";
const GUARD_ANCHOR = "x-guard-dep: &guard-dep\n  obs-guard: { condition: service_completed_successfully }\n";
const NON_EXEMPT_HANDLE =
  "\thandle {\n\t\tcrowdsec\n\t\tappsec\n\t\treverse_proxy gateway:8080 {\n\t\t\theader_up X-Forwarded-For {remote_host}\n\t\t\theader_up X-Real-IP {remote_host}\n\t\t}\n\t}\n";

/// Deployment gate falsification suite for ADRs 0084-0092.
/// Every case plants one defect in the staged deploy tree and requires tools/check-deploy.sh
/// to exit non-zero naming that defect.
export const DEPLOY_GATE: Gate = {
  id: "deploy",
  stage: ["deploy"],
  command: { command: "bash", args: ["{repo}/tools/check-deploy.sh"], env: { DEPLOY_DIR: "{root}/deploy" } },
  cases: [
    { name: "control", expect: { status: "zero" } },

    // ── observability guard matrix, overlay separation, routing, and retention ──────────────────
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
      name: "obs-guard-accepts-bootstrap-only-in-production",
      plant: [{ kind: "patch", path: "deploy/obs-guard.sh", find: "    bootstrap) ;;", replace: '    bootstrap) if [ "$has_apm" -eq 0 ]; then has_lean=1; fi ;;' }],
      expect: red("obs-guard accepted bootstrap-only in production"),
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
      name: "obs-lean-metrics-retention-shortened",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - -retentionPeriod=30d\n", replace: "      - -retentionPeriod=7d\n" }],
      expect: red("obs-lean metrics retention is 7d, expected 30d"),
    },
    {
      name: "service-assigned-to-both-observability-profiles",
      plant: [{ kind: "replaceAll", path: "deploy/docker-compose.yml", find: 'profiles: ["obs-lean"]', replace: 'profiles: ["obs-lean", "obs-apm"]', matches: 5 }],
      expect: red("is assigned to both observability profiles"),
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
    {
      name: "obs-apm-service-leaks-into-base-compose",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "  grafana:\n",
          replace: "  signoz:\n    <<: *hardening\n    profiles: [\"obs-apm\"]\n    image: signoz/signoz:v0.144.0@sha256:8890bd16bae9c6819fe5f15a6c4737da65f2aea514af40b1b27ca02232caa7fc\n    networks: [obs-net]\n    deploy: { resources: { limits: { cpus: \"1.0\", memory: 1536m, pids: 256 } } }\n    depends_on:\n      <<: *guard-dep\n  grafana:\n",
        },
      ],
      expect: red("obs-apm service signoz must live in deploy/docker-compose.apm.yml"),
    },

    // ── ADR 0086: 3-tier Dockerfile, split judge-broker/runner, llm-egress-proxy ────────────────
    {
      name: "dockerfile-readds-copy-dot-dot",
      plant: [{ kind: "patch", path: "deploy/services/Dockerfile", find: "# ── Tier 3a: Service builder (static libstdc++/libgcc, zero COPY . .) ───────────────────────────\nFROM deps-base AS builder\n", replace: "# ── Tier 3a: Service builder (static libstdc++/libgcc, zero COPY . .) ───────────────────────────\nFROM deps-base AS builder\nCOPY . .\n" }],
      expect: red("services/Dockerfile must not run COPY . ."),
    },
    {
      name: "dockerfile-drops-natsc",
      plant: [{ kind: "replaceAll", path: "deploy/services/Dockerfile", find: "nats.c", replace: "removed_dep", matches: 5 }],
      expect: red("services/Dockerfile deps-base does not install checksum-verified nats.c"),
    },
    {
      name: "runtime-slim-adds-compiler",
      plant: [{ kind: "patch", path: "deploy/services/Dockerfile", find: "      ca-certificates libbrotli1", replace: "      ca-certificates g++ libbrotli1" }],
      expect: red("runtime-slim must not ship g++"),
    },
    {
      name: "judge-broker-adds-caps",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    user: \"10001:10001\"\n    command: [\"--mode\", \"nats\", \"--role\", \"broker\"]\n", replace: "    user: \"10001:10001\"\n    cap_add: [NET_ADMIN]\n    command: [\"--mode\", \"nats\", \"--role\", \"broker\"]\n" }],
      expect: red("judge-broker adds back unexpected capability: NET_ADMIN"),
    },
    {
      name: "judge-broker-mounts-walg-key",
      plant: [
        {
          kind: "patch",
          path: "deploy/docker-compose.yml",
          find: "      - { source: judge_ro_s3_access_key_id, target: s3_access_key_id }\n",
          replace: "      - { source: walg_writer_s3_access_key_id, target: s3_access_key_id }\n",
        },
      ],
      expect: red("judge-broker must mount the read-only judge-ro Garage key"),
    },
    {
      name: "judge-runner-loses-network-none",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    network_mode: none\n", replace: "    networks: [judge-net]\n" }],
      expect: red("judge-runner must set network_mode: none"),
    },
    {
      name: "judge-runner-adds-net-admin",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - FOWNER\n      - SETFCAP\n", replace: "      - FOWNER\n      - NET_ADMIN\n      - SETFCAP\n" }],
      expect: red("judge-runner adds back unexpected capability: NET_ADMIN"),
    },
    {
      name: "judge-runner-sets-seccomp-unconfined",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - seccomp=./nsjail/judge-runner-seccomp.json\n", replace: "      - seccomp:unconfined\n" }],
      expect: red("judge-runner must not set seccomp:unconfined"),
    },
    {
      name: "judge-runner-mounts-host-cgroup",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - /sys/fs/cgroup/cms-judge:/sys/fs/cgroup/cms-judge:rw\n", replace: "      - /sys/fs/cgroup:/sys/fs/cgroup:rw\n" }],
      expect: red("judge-runner must mount only the delegated /sys/fs/cgroup/cms-judge subtree"),
    },
    {
      name: "judge-runner-seccomp-allows-ptrace",
      plant: [{ kind: "patch", path: "deploy/nsjail/judge-runner-seccomp.json", find: '        "prctl",\n', replace: '        "prctl",\n        "ptrace",\n' }],
      expect: red("judge-runner-seccomp.json must not allow ptrace"),
    },
    {
      name: "generator-gets-egress-network",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    networks: [app-net, data-net, llm-link, obs-net]\n", replace: "    networks: [app-net, data-net, llm-link, obs-net, egress]\n" }],
      expect: red("generator must be internal-only with zero egress"),
    },
    {
      name: "generator-drops-llm-proxy",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      HTTPS_PROXY: http://llm-egress-proxy:3128\n", replace: "" }],
      expect: red("generator must route HTTPS egress through llm-egress-proxy:3128"),
    },
    {
      name: "llm-proxy-drops-is-global",
      plant: [{ kind: "patch", path: "deploy/llm-egress-proxy/proxy.py", find: "        if not addr.is_global:\n", replace: "        if False:\n" }],
      expect: red("llm-egress-proxy/proxy.py must enforce post-DNS is_global public-IP filtering"),
    },

    // ── ADR 0087: segmented networks, native TLS, per-bucket keys, rootless step-ca-issuer ──────
    {
      name: "gateway-joins-data-net",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    networks: [edge, app-net]\n", replace: "    networks: [edge, app-net, data-net]\n" }],
      expect: red("gateway must sit strictly on edge and app-net"),
    },
    {
      name: "database-joins-egress",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    networks: [data-net]\n    healthcheck:\n      test: [\"CMD-SHELL\", \"pg_isready", replace: "    networks: [data-net, egress]\n    healthcheck:\n      test: [\"CMD-SHELL\", \"pg_isready" }],
      expect: red("database must sit strictly on data-net with zero egress"),
    },
    {
      name: "garage-exposed-on-data-net",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    networks: [garage-net]\n", replace: "    networks: [garage-net, data-net]\n" }],
      expect: red("garage must sit strictly on garage-net"),
    },
    {
      name: "postgres-drops-ssl",
      plant: [{ kind: "patch", path: "deploy/postgres/postgresql.conf", find: "ssl = on\n", replace: "ssl = off\n" }],
      expect: red("PostgreSQL ssl is not on"),
    },
    {
      name: "postgres-allows-cleartext-hba",
      plant: [{ kind: "patch", path: "deploy/postgres/pg_hba.conf", find: "hostnossl all           all             0.0.0.0/0               reject\n", replace: "" }],
      expect: red("pg_hba.conf must require hostssl and reject hostnossl"),
    },
    {
      name: "auth-db-url-drops-verify-full",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "postgres://cms_auth_app@database:5432/cms_auth?sslmode=verify-full&sslrootcert=/var/lib/cms-learn/tls/current/ca.crt", replace: "postgres://cms_auth_app@database:5432/cms_auth" }],
      expect: red("auth DATABASE_URL must enforce sslmode=verify-full"),
    },
    {
      name: "valkey-re-enables-cleartext-port",
      plant: [{ kind: "patch", path: "deploy/valkey/valkey.conf", find: "port 0\n", replace: "port 6379\n" }],
      expect: red("valkey must disable cleartext (port 0) and enable tls-port 6379"),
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
      name: "nats-drops-tls",
      plant: [{ kind: "patch", path: "deploy/nats/nats.conf", find: "  verify: true\n", replace: "  verify: false\n" }],
      expect: red("nats must enable native TLS with verify: true"),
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
      name: "step-ca-issuer-runs-root",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "    user: \"10001:10001\"\n    entrypoint: [\"/bin/sh\", \"/cms/step-ca/issue-certs.sh\"]\n", replace: "    user: \"0:0\"\n    entrypoint: [\"/bin/sh\", \"/cms/step-ca/issue-certs.sh\"]\n" }],
      expect: red("step-ca-issuer must run rootless as 10001:10001"),
    },
    {
      name: "step-ca-issuer-mounts-ca-data",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - step-ca-root:/certs-root:ro\n", replace: "      - step-ca-data:/home/step:ro\n      - step-ca-root:/certs-root:ro\n" }],
      expect: red("step-ca-issuer must not mount step-ca-data"),
    },
    {
      name: "step-ca-issuer-non-atomic-swap",
      plant: [{ kind: "patch", path: "deploy/step-ca/issue-certs.sh", find: "  mv -Tf \"${dir}/current.next\" \"${dir}/current\"\n", replace: "  mv \"${dir}/current.next\" \"${dir}/current\"\n" }],
      expect: red("issue-certs.sh must activate renewed certs with an atomic symlink swap"),
    },
    {
      name: "step-ca-issuer-invokes-chown",
      plant: [{ kind: "patch", path: "deploy/step-ca/issue-certs.sh", find: "  chmod 0640 \"${ver_dir}/tls.key\"\n", replace: "  chown -R 10001:10001 \"$dir\"\n  chmod 0640 \"${ver_dir}/tls.key\"\n" }],
      expect: red("rootless issue-certs.sh must not invoke chown -R"),
    },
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

    // ── ADR 0092: direct-edge Caddy XFF lock + CrowdSec + exemptions ────────────────────────────
    {
      name: "caddy-readds-private-ranges",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: "\torder rate_limit before basicauth\n", replace: "\torder rate_limit before basicauth\n\tservers {\n\t\ttrusted_proxies static private_ranges\n\t}\n" }],
      expect: red("direct-edge Caddyfile must not trust private_ranges or blanket trusted_proxies"),
    },
    {
      name: "caddy-drops-xff-overwrite",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: "\thandle @exempt_source {\n\t\tcrowdsec\n\t\trequest_body {\n\t\t\tmax_size 1MiB\n\t\t}\n\t\treverse_proxy gateway:8080 {\n\t\t\theader_up X-Forwarded-For {remote_host}\n\t\t\theader_up X-Real-IP {remote_host}\n\t\t}\n\t}\n", replace: "\thandle @exempt_source {\n\t\tcrowdsec\n\t\trequest_body {\n\t\t\tmax_size 1MiB\n\t\t}\n\t\treverse_proxy gateway:8080\n\t}\n" }],
      expect: red("not every reverse_proxy gateway:8080 block overwrites X-Forwarded-For"),
    },
    {
      name: "gateway-trusted-proxies-widened",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_GATEWAY_TRUSTED_PROXIES: 172.28.0.10/32\n", replace: "      CMS_GATEWAY_TRUSTED_PROXIES: 172.28.0.0/24\n" }],
      expect: red("gateway CMS_GATEWAY_TRUSTED_PROXIES"),
    },
    {
      name: "non-exempt-handle-drops-appsec",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: NON_EXEMPT_HANDLE, replace: "\thandle {\n\t\tcrowdsec\n\t\treverse_proxy gateway:8080 {\n\t\t\theader_up X-Forwarded-For {remote_host}\n\t\t\theader_up X-Real-IP {remote_host}\n\t\t}\n\t}\n" }],
      expect: red("the non-exempt Caddy handler never invokes the appsec directive"),
    },
    {
      name: "non-exempt-handle-drops-bouncer",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: NON_EXEMPT_HANDLE, replace: "\thandle {\n\t\tappsec\n\t\treverse_proxy gateway:8080 {\n\t\t\theader_up X-Forwarded-For {remote_host}\n\t\t\theader_up X-Real-IP {remote_host}\n\t\t}\n\t}\n" }],
      expect: red("the non-exempt Caddy handler does not apply the CrowdSec bouncer"),
    },
    {
      name: "caddy-appsec-fail-open-token-rejected",
      plant: [{ kind: "patch", path: "deploy/Caddyfile", find: "\t\tenable_hard_fails\n\t\tappsec_max_body_bytes 2097152\n", replace: "\t\tenable_hard_fails\n\t\tappsec_fail_open\n\t\tappsec_max_body_bytes 2097152\n" }],
      expect: red("Caddyfile sets appsec_fail_open; AppSec body inspection must remain fail closed"),
    },
    {
      name: "crowdsec-unscoped-rules",
      plant: [{ kind: "patchRegex", path: "deploy/docker-compose.yml", find: "crowdsecurity/appsec-virtual-patching", replace: "crowdsecurity/crs" }],
      expect: red("crowdsec uses the unscoped crowdsecurity/crs rule set"),
    },
    {
      name: "edge-exemptions-drop-bouncer",
      plant: [{ kind: "patch", path: "deploy/edge-exemptions.json", find: '"exempt_bouncer": true', replace: '"exempt_bouncer": false' }],
      expect: red("edge-exemptions.json must keep the bouncer on and AppSec off for exempt routes"),
    },

    // ── ADRs 0085, 0090, 0091: WAL spool, mirror, split keys, loopback 8444 mTLS, stack-init ────
    {
      name: "database-memory-below-2048m",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "          memory: 2048m\n          pids: 300\n", replace: "          memory: 1536m\n          pids: 300\n" }],
      expect: red("must be >= 2048m"),
    },
    {
      name: "database-gets-s3-keys",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      WALG_FILE_PREFIX: /var/lib/wal-spool/wal-g\n", replace: "      WALG_FILE_PREFIX: /var/lib/wal-spool/wal-g\n      AWS_ACCESS_KEY_ID: leak\n" }],
      expect: red("database must not hold AWS_ACCESS_KEY_ID"),
    },
    {
      name: "wal-mirror-allows-garage-endpoint",
      plant: [{ kind: "patch", path: "deploy/backup/wal-mirror.sh", find: "case \"$WALG_OFFSITE_S3_PREFIX\" in\n  *garage:3900*|*garage-tls:3900*)\n", replace: "case \"$WALG_OFFSITE_S3_PREFIX\" in\n  *never-match*)\n" }],
      expect: red("wal-mirror.sh must sync offsite and refuse local Garage endpoints"),
    },
    {
      name: "backup-drops-wal-mirror-loop",
      plant: [{ kind: "replaceAll", path: "deploy/backup/run.sh", find: "run_wal_mirror_loop", replace: "run_noop_loop", matches: 2 }],
      expect: red("backup/run.sh must run continuous WAL mirror and periodic Garage restic loops"),
    },
    {
      name: "archive-timeout-exceeds-rpo",
      plant: [{ kind: "patch", path: "deploy/postgres/postgresql.conf", find: "archive_timeout = 300", replace: "archive_timeout = 600" }],
      expect: red("archive_timeout is 600s; RPO <= 5 min requires <=300s"),
    },
    {
      name: "restic-backup-runs-prune-on-production",
      plant: [{ kind: "append", path: "deploy/backup/restic-garage.sh", content: "\nrestic forget --keep-daily 1 --prune\n" }],
      expect: red("production restic backup runs forget/prune on the backup host"),
    },
    {
      name: "garage-snapshot-after-basebackup",
      plant: [{ kind: "patch", path: "deploy/backup/run.sh", find: '  if ! bash "${HERE}/restic-garage.sh"; then\n', replace: "  if false; then\n" }],
      expect: red("Garage snapshot must complete before the PostgreSQL base backup"),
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
      name: "auth-mounts-control-seal-key",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - { source: auth_seal_master_key, target: auth_seal_master_key }\n", replace: "      - { source: control_seal_master_key, target: auth_seal_master_key }\n" }],
      expect: red("auth must mount auth_seal_master_key only"),
    },
    {
      name: "generator-plaintext-seal-key-env",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_GENERATOR_SEAL_KEY_FILE: /run/secrets/generator_seal_key\n", replace: "      CMSLEARN_SEAL_KEY: plaintext\n      CMS_GENERATOR_SEAL_KEY_FILE: /run/secrets/generator_seal_key\n" }],
      expect: red("generator must not receive plaintext seal key via environment variable"),
    },
    {
      name: "control-readds-admin-socket",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_ADMIN_MTLS_LISTEN_ADDR: 0.0.0.0:8444\n", replace: "      CMS_ADMIN_MTLS_LISTEN_ADDR: 0.0.0.0:8444\n      CMS_ADMIN_SOCKET: /run/cmslearn/admin.sock\n" }],
      expect: red("control must replace container-trapped CMS_ADMIN_SOCKET with loopback mTLS 8444"),
    },
    {
      name: "control-8444-not-loopback",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - \"127.0.0.1:8444:8444\"\n", replace: "      - \"8444:8444\"\n" }],
      expect: red("only proxy may publish a public port (control publishes 8444)"),
    },
    {
      name: "stack-init-drops-wal-g-isolation",
      plant: [{ kind: "replaceAll", path: "deploy/stack-init/init.sh", find: "walg-writer", replace: "shared-writer", matches: 3 }],
      expect: red("stack-init/init.sh is missing walg-writer provisioning"),
    },

    // ── hardening, image pinning, docker.sock, tmpfs, bootstrap ─────────────────────────────────
    {
      name: "image-not-pinned-by-digest",
      plant: [{ kind: "patchRegex", path: "deploy/docker-compose.yml", find: "(crowdsecurity/crowdsec:v1\\.8\\.2)@sha256:[0-9a-f]{64}", replace: "$1" }],
      expect: red("image for crowdsec is not pinned by digest"),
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
      name: "docker-socket-mounted",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      - ./Caddyfile:/etc/caddy/Caddyfile:ro\n", replace: "      - ./Caddyfile:/etc/caddy/Caddyfile:ro\n      - /var/run/docker.sock:/var/run/docker.sock\n" }],
      expect: red("a service mounts docker.sock; zero docker.sock is the contract"),
    },
    {
      name: "gateway-holds-database-credentials",
      plant: [{ kind: "patch", path: "deploy/docker-compose.yml", find: "      CMS_GATEWAY_ADMIN_ENDPOINT: https://control:8443\n", replace: "      CMS_GATEWAY_ADMIN_ENDPOINT: https://control:8443\n      DATABASE_URL: postgres://cms_auth_app@database:5432/cms_auth\n" }],
      expect: red("gateway holds database credentials"),
    },
    {
      name: "bootstrap-applies-down-migration",
      plant: [{ kind: "patch", path: "deploy/postgres/bootstrap.sh", find: "    /^-- migrate:down/ { in_up = 0; exit }\n", replace: "" }],
      expect: red("bootstrap applies the migrate:down section"),
    },
  ],
};
