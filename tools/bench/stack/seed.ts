import { createHash } from "node:crypto";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

import {
  TASK_ANSWER,
  TASK_ARCHIVE_KEY,
  TASK_INPUT,
  TASK_LANGUAGES,
  TASK_SLUG,
  TASK_STATEMENT,
  TASK_TITLE,
  TASK_TOPIC,
  TASK_VERSION,
  CERTIFICATION_ID,
  PRINCIPAL_ID,
  PROOF_DISPLAY_NAME,
  PROOF_EMAIL,
  VISIBILITY_GRANT_ID,
  proofPassword,
  taskBucket,
} from "./fixture.ts";
import { GatewaySession } from "./gateway.ts";
import {
  Checks,
  composeVolume,
  main,
  psql,
  psqlJson,
  requireDocker,
  requireCommand,
  ROOT,
  run as runCommand,
  runBunOnNetwork,
  type RunResult,
  serviceImage,
  sqlText,
} from "./lib.ts";

export const CHECKER_SOURCE = `#include <stdio.h>

static long read_all(const char *path, char *buffer, long cap) {
  FILE *file = fopen(path, "rb");
  if (file == NULL) return -1;
  long length = 0;
  int value = 0;
  while (length < cap && (value = fgetc(file)) != EOF) {
    buffer[length++] = (char)value;
  }
  fclose(file);
  return length;
}

static long trimmed_length(const char *buffer, long length) {
  while (length > 0) {
    char ch = buffer[length - 1];
    if (ch == ' ' || ch == '\\n' || ch == '\\r' || ch == '\\t') {
      length--;
    } else {
      break;
    }
  }
  return length;
}

int main(int argc, char **argv) {
  if (argc != 4) return 3;
  char output[65536];
  char answer[65536];
  long output_len = read_all(argv[2], output, (long)sizeof output);
  long answer_len = read_all(argv[3], answer, (long)sizeof answer);
  if (output_len < 0 || answer_len < 0) return 3;
  output_len = trimmed_length(output, output_len);
  answer_len = trimmed_length(answer, answer_len);
  if (output_len != answer_len) return 1;
  for (long index = 0; index < output_len; ++index) {
    if (output[index] != answer[index]) return 1;
  }
  return 0;
}
`;

export interface ArchiveEntry {
  name: string;
  data: Uint8Array;
  mode: number;
}

function writeText(target: Uint8Array, offset: number, text: string): void {
  for (let index = 0; index < text.length; index += 1) {
    target[offset + index] = text.charCodeAt(index) & 0xff;
  }
}

function writeOctal(target: Uint8Array, offset: number, width: number, value: number): void {
  writeText(target, offset, value.toString(8).padStart(width - 1, "0"));
  target[offset + width - 1] = 0;
}

function tarHeader(entry: ArchiveEntry): Uint8Array {
  const header = new Uint8Array(512);
  writeText(header, 0, entry.name);
  writeOctal(header, 100, 8, entry.mode);
  writeOctal(header, 108, 8, 0);
  writeOctal(header, 116, 8, 0);
  writeOctal(header, 124, 12, entry.data.length);
  writeOctal(header, 136, 12, 0);
  header.fill(0x20, 148, 156);
  writeText(header, 156, "0");
  writeText(header, 257, "ustar");
  writeText(header, 263, "00");
  let checksum = 0;
  for (const byte of header) {
    checksum += byte;
  }
  writeText(header, 148, checksum.toString(8).padStart(6, "0"));
  header[154] = 0;
  header[155] = 0x20;
  return header;
}

export function buildArchive(entries: ArchiveEntry[]): Uint8Array {
  const total =
    entries.reduce((sum, entry) => sum + 512 + Math.ceil(entry.data.length / 512) * 512, 0) + 1024;
  const archive = new Uint8Array(total);
  let offset = 0;
  for (const entry of entries) {
    archive.set(tarHeader(entry), offset);
    offset += 512;
    archive.set(entry.data, offset);
    offset += Math.ceil(entry.data.length / 512) * 512;
  }
  return archive;
}

function sha256Hex(data: Uint8Array | string): string {
  return createHash("sha256").update(data).digest("hex");
}

function compileChecker(workDir: string): Uint8Array {
  const image = serviceImage("judge-runner");
  const uid = typeof process.getuid === "function" ? process.getuid() : 0;
  const gid = typeof process.getgid === "function" ? process.getgid() : 0;
  writeFileSync(join(workDir, "checker.c"), CHECKER_SOURCE);
  let last: RunResult = { exitCode: 1, stdout: "", stderr: "" };
  for (const compiler of ["/usr/bin/gcc", "/usr/local/bin/gcc"]) {
    last = runCommand("docker", [
      "run",
      "--rm",
      "--network",
      "none",
      "--user",
      `${uid}:${gid}`,
      "-v",
      `${workDir}:/work:rw`,
      "-w",
      "/work",
      "--entrypoint",
      compiler,
      image,
      "-static",
      "-O2",
      "-o",
      "/work/checker",
      "/work/checker.c",
    ]);
    if (last.exitCode === 0) {
      return new Uint8Array(readFileSync(join(workDir, "checker")));
    }
  }
  throw new Error(
    `checker compile failed: ${(last.stderr || last.stdout).trim().slice(0, 400)}`,
  );
}

function uploadArchive(archivePath: string, bucket: string): void {
  const keyDir = join(ROOT, "deploy/secrets/s3_keys");
  const accessKey = readFileSync(join(keyDir, "bank-rw.access_key_id"), "utf8").trim();
  const secretKey = readFileSync(join(keyDir, "bank-rw.secret_access_key"), "utf8").trim();
  const result = runBunOnNetwork(
    [
      "/stack/tools/bench/stack/net.ts",
      "s3-put",
      "--endpoint",
      "https://garage-tls:3900",
      "--region",
      "us-east-1",
      "--ca-file",
      "/certs-root/root_ca.crt",
      "--bucket",
      bucket,
      "--key",
      TASK_ARCHIVE_KEY,
      "--file",
      "/tmp/archive.tar",
    ],
    {
      env: {
        AWS_ACCESS_KEY_ID: accessKey,
        AWS_SECRET_ACCESS_KEY: secretKey,
      },
      copyFiles: [{ source: archivePath, name: "archive.tar" }],
      mounts: [{ source: composeVolume("step-ca-root"), target: "/certs-root", readOnly: true }],
      timeoutMs: 60000,
    },
  );
  if (result.exitCode !== 0) {
    throw new Error(`task archive upload failed: ${(result.stderr || result.stdout).trim().slice(0, 400)}`);
  }
  const summary = JSON.parse(result.stdout.trim()) as {
    verified?: boolean;
    sha256?: string;
    size?: number;
  };
  if (summary.verified !== true) {
    throw new Error(`task archive upload was not verified: ${result.stdout.trim().slice(0, 300)}`);
  }
}

export function authSql(passwordHash: string): string {
  return `
INSERT INTO principals (id, kind, email, display_name, status, preferred_locale, password_hash, capabilities)
VALUES (
  ${sqlText(PRINCIPAL_ID)}::uuid,
  'learner',
  ${sqlText(PROOF_EMAIL)},
  ${sqlText(PROOF_DISPLAY_NAME)},
  'active',
  'en',
  ${sqlText(passwordHash)},
  ARRAY['content:read', 'submission:read', 'classroom:read']
)
ON CONFLICT (id) DO UPDATE SET
  email = EXCLUDED.email,
  display_name = EXCLUDED.display_name,
  status = 'active',
  password_hash = EXCLUDED.password_hash,
  capabilities = EXCLUDED.capabilities,
  updated_at = now();
`;
}

export function bankSql(archiveSha: string, archiveSize: number, contentHash: string, bucket: string): string {
  const slug = sqlText(TASK_SLUG);
  const bucketLiteral = sqlText(bucket);
  const archiveKey = sqlText(TASK_ARCHIVE_KEY);
  const sha = sqlText(archiveSha);
  return `
INSERT INTO topics (id, label_en, label_th)
VALUES (${sqlText(TASK_TOPIC)}, 'Proof', 'Proof')
ON CONFLICT (id) DO NOTHING;

INSERT INTO task_revisions (
  task_id, task_version, ownership_mode, origin, task_kind, checker_kind, status,
  certification_outcome, title_en, title_th, difficulty, topic_ids, time_limit_ms,
  memory_used_limit_mb, memory_reserved_limit_mb, points, allowed_languages,
  examples_json, subtasks_json, statement_en_html, statement_th_html, starter_source,
  archive_bucket, archive_key, archive_sha256, archive_size_bytes, content_hash_sha256
) VALUES (
  ${slug}, ${TASK_VERSION}, 'platform_managed', 'original', 'batch', 'standard', 'draft',
  'pending', ${sqlText(TASK_TITLE)}, ${sqlText(TASK_TITLE)}, 800, ARRAY[${sqlText(TASK_TOPIC)}], 2000,
  256, 512, 100, ARRAY[${TASK_LANGUAGES.map(sqlText).join(", ")}],
  '[]'::jsonb, '[]'::jsonb, ${sqlText(TASK_STATEMENT)}, ${sqlText(TASK_STATEMENT)}, '',
  ${bucketLiteral}, ${archiveKey}, ${sha}, ${archiveSize}, ${sqlText(contentHash)}
)
ON CONFLICT (task_id, task_version) DO NOTHING;

INSERT INTO task_revision_translations (task_id, task_version, locale_tag, title, statement_html)
SELECT task_id, task_version, 'en', title_en, statement_en_html
  FROM task_revisions
 WHERE task_id = ${slug} AND task_version = ${TASK_VERSION} AND status = 'draft'
ON CONFLICT (task_id, task_version, locale_tag) DO NOTHING;

INSERT INTO task_revision_translations (task_id, task_version, locale_tag, title, statement_html)
SELECT task_id, task_version, 'th', title_th, statement_th_html
  FROM task_revisions
 WHERE task_id = ${slug} AND task_version = ${TASK_VERSION} AND status = 'draft'
ON CONFLICT (task_id, task_version, locale_tag) DO NOTHING;

INSERT INTO certification_records (
  id, task_id, task_version, outcome, commit_id, judge_run_id, checks_json, evidence_json
) VALUES (
  ${sqlText(CERTIFICATION_ID)}::uuid, ${slug}, ${TASK_VERSION}, 'verified', 'w17-proof',
  'w17-proof-seed', '[{"check": "w17-proof-seed"}]'::jsonb,
  '{"source": "tools/bench/stack/seed.ts"}'::jsonb
)
ON CONFLICT (id) DO NOTHING;

UPDATE task_revisions
   SET status = 'published',
       certification_outcome = 'verified',
       published_at = COALESCE(published_at, now())
 WHERE task_id = ${slug}
   AND task_version = ${TASK_VERSION}
   AND (status IS DISTINCT FROM 'published'
        OR certification_outcome IS DISTINCT FROM 'verified'
        OR published_at IS NULL);

INSERT INTO task_visibility_grants (
  id, task_id, scope_kind, scope_id, allow, granted_by_principal_id
) VALUES (
  ${sqlText(VISIBILITY_GRANT_ID)}::uuid, ${slug}, 'public', '', true, ${sqlText(PRINCIPAL_ID)}::uuid
)
ON CONFLICT (task_id, scope_kind, scope_id) DO NOTHING;
`;
}

interface TaskRow {
  status: string;
  certification_outcome: string;
  archive_sha256: string;
  archive_size_bytes: number;
  archive_key: string;
  published: boolean;
  grants: number;
  cert_rows: number;
  translations: number;
  translation_locales: string;
}

interface PrincipalRow {
  id: string;
  email: string;
  status: string;
  hash_length: number;
}

function verifyDatabase(checks: Checks, archiveSha: string, archiveSize: number): void {
  const principalSql = `
SELECT json_build_object(
  'id', id::text,
  'email', email,
  'status', status,
  'hash_length', length(password_hash)
)
FROM principals WHERE id = ${sqlText(PRINCIPAL_ID)}::uuid;
`;
  const principal = psqlJson<PrincipalRow | null>("cms_auth", principalSql);
  checks.record(
    "proof principal row",
    principal !== null && principal.status === "active" && (principal.hash_length ?? 0) > 20,
    principal === null
      ? "missing"
      : `id ${principal.id}, email ${principal.email}, status ${principal.status}, hash length ${principal.hash_length}`,
  );
  const taskSql = `
SELECT json_build_object(
  'status', t.status,
  'certification_outcome', t.certification_outcome,
  'archive_sha256', t.archive_sha256,
  'archive_size_bytes', t.archive_size_bytes,
  'archive_key', t.archive_key,
  'published', t.published_at IS NOT NULL,
  'grants', (SELECT count(*) FROM task_visibility_grants g
              WHERE g.task_id = t.task_id AND g.scope_kind = 'public' AND g.allow),
  'cert_rows', (SELECT count(*) FROM certification_records c
                 WHERE c.task_id = t.task_id AND c.task_version = t.task_version
                   AND c.outcome = 'verified'),
  'translations', (SELECT count(*) FROM task_revision_translations x
                   WHERE x.task_id = t.task_id AND x.task_version = t.task_version),
  'translation_locales', (SELECT COALESCE(string_agg(x.locale_tag, ',' ORDER BY x.locale_tag), '')
                          FROM task_revision_translations x
                          WHERE x.task_id = t.task_id AND x.task_version = t.task_version)
)
FROM task_revisions t
WHERE t.task_id = ${sqlText(TASK_SLUG)} AND t.task_version = ${TASK_VERSION};
`;
  const task = psqlJson<TaskRow | null>("cms_bank", taskSql);
  const ok =
    task !== null &&
    task.status === "published" &&
    task.certification_outcome === "verified" &&
    task.published === true &&
    task.archive_sha256 === archiveSha &&
    Number(task.archive_size_bytes) === archiveSize &&
    Number(task.grants) >= 1 &&
    Number(task.cert_rows) >= 1 &&
    Number(task.translations) >= 2 &&
    task.translation_locales.split(",").includes("en") &&
    task.translation_locales.split(",").includes("th");
  checks.record(
    "published bank task row",
    ok,
    task === null
      ? "missing"
      : `${TASK_SLUG}@${TASK_VERSION} ${task.status}/${task.certification_outcome}, ` +
        `archive ${task.archive_key} sha256 ${task.archive_sha256.slice(0, 12)}..., ` +
        `${task.archive_size_bytes} bytes, public grants ${task.grants}, verified certs ${task.cert_rows}, ` +
        `translations [${task.translation_locales}]`,
  );
}

function verifyGateway(checks: Checks): void {
  const session = GatewaySession.login(PROOF_EMAIL, proofPassword());
  try {
    const detail = session.request("GET", `/api/v1/tasks/${encodeURIComponent(TASK_SLUG)}`);
    const detailJson = (detail.json ?? {}) as Record<string, unknown>;
    const languages = Array.isArray(detailJson.languages) ? detailJson.languages.map(String) : [];
    const detailOk =
      detail.status === 200 &&
      detailJson.slug === TASK_SLUG &&
      TASK_LANGUAGES.every((language) => languages.includes(language));
    checks.record(
      "gateway task detail via bank RPC",
      detailOk,
      `HTTP ${detail.status}, slug ${String(detailJson.slug)}, languages [${languages.join(", ")}]`,
    );
    const list = session.request(
      "GET",
      `/api/v1/tasks?q=${encodeURIComponent(TASK_SLUG)}`,
    );
    const listJson = (list.json ?? {}) as Record<string, unknown>;
    const items = Array.isArray(listJson.items) ? listJson.items : [];
    const slugs = items.map((item) => String((item as Record<string, unknown>).slug));
    checks.record(
      "gateway task list",
      list.status === 200 && slugs.includes(TASK_SLUG),
      `HTTP ${list.status}, items [${slugs.join(", ")}]`,
    );
  } finally {
    session.dispose();
  }
}

async function run(): Promise<number> {
  requireDocker();
  requireCommand("curl");
  const checks = new Checks();
  const workDir = mkdtempSync(join(tmpdir(), "cms-seed-"));
  try {
    const checker = compileChecker(workDir);
    const archive = buildArchive([
      { name: "input.txt", data: new TextEncoder().encode(TASK_INPUT), mode: 0o644 },
      { name: "answer.txt", data: new TextEncoder().encode(TASK_ANSWER), mode: 0o644 },
      { name: "checker", data: checker, mode: 0o755 },
    ]);
    const archiveSha = sha256Hex(archive);
    const contentHash = sha256Hex(`${TASK_SLUG}|${TASK_VERSION}|${archiveSha}`);
    const bucket = taskBucket();
    const archivePath = join(workDir, "archive.tar");
    writeFileSync(archivePath, archive);
    uploadArchive(archivePath, bucket);
    checks.ok(
      "task archive in Garage",
      `${bucket}/${TASK_ARCHIVE_KEY} ${archive.length} bytes sha256 ${archiveSha.slice(0, 12)}...`,
    );
    const passwordHash = await Bun.password.hash(proofPassword(), { algorithm: "argon2id" });
    psql("cms_auth", authSql(passwordHash));
    checks.ok("seeded auth principal", `${PROOF_EMAIL} (${PRINCIPAL_ID}) with Argon2id password hash`);
    psql("cms_bank", bankSql(archiveSha, archive.length, contentHash, bucket));
    checks.ok("seeded bank task", `${TASK_SLUG}@${TASK_VERSION} published`);
    verifyDatabase(checks, archiveSha, archive.length);
    verifyGateway(checks);
  } finally {
    rmSync(workDir, { recursive: true, force: true });
  }
  return checks.finish("stack seed");
}

if (import.meta.main) {
  await main(run);
}
