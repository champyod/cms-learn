import type { FalsifyCase, Gate } from "../contract.ts";

const red = (message: string): FalsifyCase["expect"] => ({ status: "non-zero", message, messageMatch: "case-insensitive" });

/// The live E2E harness's static contract: six logical databases and roles, step-ca 24h mTLS with zero
/// docker.sock, seven NATS JetStream streams, Valkey allkeys-lfu, Garage S3. Each case breaks one contract
/// item in the staged deploy tree and requires the harness to name it. The PostgreSQL live half runs where
/// a server exists; the other live pieces report blocked with their prerequisites.
export const E2E_GATE: Gate = {
  id: "e2e",
  stage: ["deploy", "services", "tools"],
  command: { command: "bash", args: ["tools/bench/e2e/run.sh", "--static-only"] },
  cases: [
    {
      name: "control",
      expect: { status: "zero" },
    },
    {
      name: "nats-stream-removed",
      plant: [{ kind: "patch", path: "deploy/nats/streams.json", find: '"name": "CMS_DLQ"', replace: '"name": "CMS_DLQ_REMOVED"' }],
      expect: red("deploy/nats/streams.json defines no stream CMS_DLQ"),
    },
    {
      name: "nats-required-header-removed",
      plant: [
        {
          kind: "json",
          path: "deploy/nats/streams.json",
          edits: [{ kind: "removeValue", pointer: ["wire_framing", "required_headers"], value: "traceparent" }],
        },
      ],
      expect: red("does not require NATS header traceparent"),
    },
    {
      name: "workqueue-discards-old",
      plant: [
        {
          kind: "json",
          path: "deploy/nats/streams.json",
          edits: [{ kind: "set", pointer: ["streams", { match: "name", equals: "CMS_JUDGE_JOBS" }, "discard"], value: "old" }],
        },
      ],
      expect: red("CMS_JUDGE_JOBS must be a workqueue with discard new"),
    },
    {
      name: "service-init-migration-missing",
      plant: [{ kind: "remove", path: "services/bank/migrations/0001_init.sql" }],
      expect: red("services/bank/migrations has no 0001_init.sql"),
    },
    {
      name: "service-migrations-missing",
      plant: [{ kind: "remove", path: "services/bank/migrations" }],
      expect: red("services/bank/migrations holds no forward migration for cms_bank"),
    },
    {
      name: "app-role-connection-limit-changed",
      plant: [
        {
          kind: "patch",
          path: "deploy/postgres/roles.sql",
          find: "CREATE ROLE cms_auth_app WITH LOGIN PASSWORD :'auth_app_password' CONNECTION LIMIT 20 ",
          replace: "CREATE ROLE cms_auth_app WITH LOGIN PASSWORD :'auth_app_password' CONNECTION LIMIT 50 ",
        },
      ],
      expect: red("does not create cms_auth_app with CONNECTION LIMIT 20"),
    },
    {
      name: "app-role-statement-timeout-removed",
      plant: [{ kind: "patch", path: "deploy/postgres/roles.sql", find: "ALTER ROLE cms_auth_app SET statement_timeout = '5s';\n", replace: "" }],
      expect: red("sets no statement_timeout on cms_auth_app"),
    },
    {
      name: "public-database-access-not-revoked",
      plant: [{ kind: "patch", path: "deploy/postgres/roles.sql", find: "REVOKE ALL ON DATABASE cms_auth FROM PUBLIC;\n", replace: "" }],
      expect: red("does not revoke PUBLIC database access"),
    },
    {
      name: "gateway-gets-a-database-role",
      plant: [{ kind: "append", path: "deploy/postgres/roles.sql", content: "\nCREATE ROLE cms_gateway_app LOGIN;\n" }],
      expect: red("gives gateway or judge a PostgreSQL role; both hold zero DB credentials"),
    },
    {
      name: "docker-socket-reference-in-compose",
      plant: [{ kind: "append", path: "deploy/docker-compose.yml", content: "\nx-falsify-socket: /var/run/docker.sock\n" }],
      expect: red("references docker.sock"),
    },
    {
      name: "step-ca-leaf-ttl-not-24h",
      plant: [{ kind: "patch", path: "deploy/step-ca/claims.json", find: '"maxTLSCertDuration": "24h"', replace: '"maxTLSCertDuration": "12h"' }],
      expect: red("configures no 24h certificate TTL"),
    },
    {
      name: "valkey-policy-not-allkeys-lfu",
      plant: [{ kind: "patch", path: "deploy/valkey/valkey.conf", find: "maxmemory-policy allkeys-lfu", replace: "maxmemory-policy noeviction" }],
      expect: red("configures no Valkey maxmemory-policy allkeys-lfu"),
    },
    {
      name: "manifest-ttl-drifts",
      plant: [
        {
          kind: "json",
          path: "tools/bench/e2e/manifest.json",
          edits: [{ kind: "set", pointer: ["valkey", "namespaces", "auth.jwks"], value: 60 }],
        },
      ],
      expect: red("e2e manifest namespace auth.jwks TTL is 60, backend-spec requires 3600s"),
    },
  ],
};
