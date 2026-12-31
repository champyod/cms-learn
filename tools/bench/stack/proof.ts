import { mkdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";

import {
  TASK_LANGUAGES,
  TASK_SLUG,
  PROOF_EMAIL,
  proofPassword,
} from "./fixture.ts";
import { GatewaySession, postJson, type ApiResponse, type SseEvent } from "./gateway.ts";
import {
  Checks,
  compose,
  composeVolume,
  main,
  psqlJson,
  requireCommand,
  requireDocker,
  runBunOnNetwork,
  scratchDir,
  sqlText,
} from "./lib.ts";

const SOLUTIONS: Record<string, string> = {
  cpp20:
    "#include <iostream>\n" +
    "int main() {\n" +
    "  long long a = 0;\n" +
    "  long long b = 0;\n" +
    '  if (std::cin >> a >> b) std::cout << (a + b) << "\\n";\n' +
    "  return 0;\n" +
    "}\n",
  python3_cpython: "a, b = map(int, input().split())\nprint(a + b)\n",
  java_lts:
    "import java.io.BufferedReader;\n" +
    "import java.io.InputStreamReader;\n\n" +
    "public class Main {\n" +
    "  public static void main(String[] args) throws Exception {\n" +
    "    BufferedReader reader = new BufferedReader(new InputStreamReader(System.in));\n" +
    '    String[] parts = reader.readLine().trim().split("\\\\s+");\n' +
    "    System.out.println(Long.parseLong(parts[0]) + Long.parseLong(parts[1]));\n" +
    "  }\n" +
    "}\n",
  rust:
    "use std::io::Read;\n" +
    "fn main() {\n" +
    '    let mut input = String::new();\n' +
    '    std::io::stdin().read_to_string(&mut input).expect("read stdin");\n' +
    "    let numbers: Vec<i64> = input\n" +
    "        .split_whitespace()\n" +
    '        .map(|value| value.parse().expect("number"))\n' +
    "        .collect();\n" +
    '    println!("{}", numbers[0] + numbers[1]);\n' +
    "}\n",
};

interface Accepted {
  submission_id: string;
  run_id: string;
  stream_url: string;
}

interface StreamState {
  messages?: number;
  last_seq?: number;
  consumer_count?: number;
  subjects?: Record<string, number>;
}

interface ConsumerSummary {
  delivered?: { stream_seq?: number };
  ack_floor?: { stream_seq?: number };
  num_ack_pending?: number;
  num_pending?: number;
  num_redelivered?: number;
}

interface NatsStatus {
  jobs: { error: string | null; state: StreamState | null };
  events: { error: string | null; state: StreamState | null };
  consumer: ConsumerSummary | null;
  consumer_error: string | null;
}

interface TestRow {
  position: number;
  ordinal: number;
  verdict: string;
  time_ms: number;
  memory_kb: number;
}

interface SubtaskRow {
  position: number;
  earned: number;
  max: number;
  verdict: string;
}

interface DbRunRow {
  submission_id: string;
  language: string;
  task_id: string;
  task_version: number;
  run_id: string;
  status: string;
  verdict: string;
  total_score: number;
  max_score: number;
  max_time_ms: number;
  max_memory_kb: number;
  sandbox_profile_version: string;
  finished_at: string | null;
  subtasks: SubtaskRow[];
  tests: TestRow[];
  outbox_published: number;
}

interface RunEvidence {
  language: string;
  accepted: Accepted;
  events: SseEvent[];
  sse: { endedBy: string; eventCount: number };
  status: ApiResponse;
  db: DbRunRow | null;
}

function asRecord(value: unknown): Record<string, unknown> {
  return typeof value === "object" && value !== null ? (value as Record<string, unknown>) : {};
}

function asNumber(value: unknown): number | null {
  return typeof value === "number" && Number.isFinite(value) ? value : null;
}

function eventSeq(event: SseEvent): number | null {
  return asNumber(asRecord(event.json).event_seq);
}

function fetchNatsStatus(): NatsStatus {
  const natsUrl = process.env.CMS_PROOF_NATS_URL ?? "tls://nats:4222";
  const result = runBunOnNetwork(
    [
      "/stack/tools/bench/stack/net.ts",
      "nats-status",
      "--url",
      natsUrl,
      "--ca-file",
      "/certs/current/ca.crt",
      "--cert-file",
      "/certs/current/tls.crt",
      "--key-file",
      "/certs/current/tls.key",
    ],
    {
      groups: ["10001"],
      mounts: [{ source: composeVolume("step-ca-cert-stack-init"), target: "/certs", readOnly: true }],
      timeoutMs: 30000,
    },
  );
  if (result.exitCode !== 0) {
    throw new Error(`nats-status failed: ${(result.stderr || result.stdout).trim().slice(0, 400)}`);
  }
  return JSON.parse(result.stdout.trim()) as NatsStatus;
}

function dbRunRow(submissionId: string): DbRunRow | null {
  const sql = `
SELECT json_build_object(
  'submission_id', s.id::text,
  'language', s.language,
  'task_id', s.task_id,
  'task_version', s.task_version,
  'run_id', r.id::text,
  'status', r.status,
  'verdict', r.verdict,
  'total_score', r.total_score,
  'max_score', r.max_score,
  'max_time_ms', r.max_time_ms,
  'max_memory_kb', r.max_memory_kb,
  'sandbox_profile_version', r.sandbox_profile_version,
  'finished_at', r.finished_at::text,
  'subtasks', (
    SELECT COALESCE(json_agg(json_build_object(
      'position', x.subtask_position, 'earned', x.earned_points,
      'max', x.max_points, 'verdict', x.aggregate_verdict)), '[]'::json)
    FROM subtask_results x WHERE x.run_id = r.id
  ),
  'tests', (
    SELECT COALESCE(json_agg(json_build_object(
      'position', x.subtask_position, 'ordinal', x.test_ordinal, 'verdict', x.verdict,
      'time_ms', x.time_ms, 'memory_kb', x.memory_kb)), '[]'::json)
    FROM testcase_results x WHERE x.run_id = r.id
  ),
  'outbox_published', (
    SELECT count(*) FROM outbox_events o
    WHERE o.aggregate_id = r.id::text AND o.published_at IS NOT NULL
  )
)
FROM submissions s
JOIN submission_runs r ON r.id = s.active_run_id
WHERE s.id = ${sqlText(submissionId)}::uuid;
`;
  return psqlJson<DbRunRow | null>("cms_submission", sql);
}

async function collectEvents(
  session: GatewaySession,
  streamUrl: string,
  deadlineMs: number,
): Promise<SseEvent[]> {
  const events: SseEvent[] = [];
  const deadline = Date.now() + deadlineMs;
  let cursor = 0;
  let first = true;
  while (Date.now() < deadline) {
    const nextAfter = cursor > 0 ? cursor : 1;
    const query = first ? "" : `?after_event_seq=${nextAfter}`;
    first = false;
    const remaining = Math.max(1000, deadline - Date.now());
    const chunk = await session.stream(`${streamUrl}${query}`, {
      timeoutMs: Math.min(15000, remaining),
    });
    events.push(...chunk.events);
    for (const event of chunk.events) {
      const seq = eventSeq(event);
      if (seq !== null && seq > cursor) {
        cursor = seq;
      }
    }
    if (events.some((event) => event.event === "run" || event.event === "system_failed")) {
      break;
    }
    if (chunk.events.length === 0) {
      await Bun.sleep(250);
    }
  }
  return events;
}

function assessSse(checks: Checks, run: RunEvidence): void {
  const runEvent = run.events.find((event) => event.event === "run");
  const data = asRecord(runEvent?.json);
  const score = asNumber(data.score);
  const maxScore = asNumber(data.max_score);
  const ok =
    runEvent !== undefined &&
    data.run_state === "finished" &&
    data.verdict === "ok" &&
    score === 100 &&
    maxScore === 100;
  checks.record(
    `SSE run event (${run.language})`,
    ok,
    runEvent === undefined
      ? `${run.events.length} event(s), no run event: [${run.events.map((event) => event.event).join(", ")}]`
      : `event=run data=${JSON.stringify(runEvent.json)} (captured ${run.events.length} event(s))`,
  );
  const testEvents = run.events.filter((event) => event.event === "test");
  const testVerdict = (event: SseEvent): string => {
    const payload = asRecord(event.json);
    const nested = asRecord(payload.test);
    return String(nested.verdict ?? payload.verdict ?? "missing");
  };
  const testOk = testEvents.some((event) => testVerdict(event) === "ok");
  checks.record(
    `SSE test event (${run.language})`,
    testOk,
    testEvents.length === 0
      ? "no test event"
      : `test event verdicts [${testEvents.map(testVerdict).join(", ")}]`,
  );
}

function assessStatus(checks: Checks, run: RunEvidence): void {
  const json = asRecord(run.status.json);
  const ok =
    run.status.status === 200 &&
    json.state === "finished" &&
    json.verdict === "ok" &&
    asNumber(json.score) === 100 &&
    asNumber(json.max_score) === 100;
  checks.record(
    `gateway submission status (${run.language})`,
    ok,
    `HTTP ${run.status.status} state=${String(json.state)} verdict=${String(json.verdict)} ` +
      `score=${String(json.score)}/${String(json.max_score)}`,
  );
}

function assessDatabase(checks: Checks, run: RunEvidence): void {
  const db = run.db;
  if (db === null) {
    checks.fail(`submission DB rows (${run.language})`, "no submission run row");
    return;
  }
  const testsOk = db.tests.length >= 1 && db.tests.every((test) => test.verdict === "ok");
  const subtasksOk = db.subtasks.length >= 1 && db.subtasks.every((row) => row.verdict === "ok");
  const ok =
    db.task_id === TASK_SLUG &&
    db.language === run.language &&
    db.status === "finished" &&
    db.verdict === "ok" &&
    Number(db.total_score) === 100 &&
    Number(db.max_score) === 100 &&
    Number(db.max_time_ms) >= 0 &&
    Number(db.max_memory_kb) >= 0 &&
    db.sandbox_profile_version.startsWith("nsjail") &&
    testsOk &&
    subtasksOk &&
    Number(db.outbox_published) >= 1 &&
    db.finished_at !== null;
  checks.record(
    `submission DB rows (${run.language})`,
    ok,
    `run ${db.run_id} ${db.status}/${db.verdict} score ${db.total_score}/${db.max_score} ` +
      `time ${db.max_time_ms}ms memory ${db.max_memory_kb}kB profile ${db.sandbox_profile_version} ` +
      `tests ${db.tests.map((test) => `${test.ordinal}:${test.verdict}`).join(",")} ` +
      `outbox published ${db.outbox_published}`,
  );
  const nsjailOk =
    db.sandbox_profile_version === "nsjail-kafel-cgroupsv2-v1" &&
    db.tests.length >= 1 &&
    db.tests.every((test) => test.verdict === "ok");
  checks.record(
    `judge nsjail execution (${run.language})`,
    nsjailOk,
    `profile ${db.sandbox_profile_version}, ${db.max_time_ms} ms, ${db.max_memory_kb} kB cgroup peak`,
  );
}

function assessNats(checks: Checks, before: NatsStatus, after: NatsStatus, runIds: string[]): void {
  const jobsBefore = before.jobs.state?.last_seq ?? 0;
  const jobsAfter = after.jobs.state?.last_seq ?? null;
  const jobsDelta = jobsAfter === null ? 0 : jobsAfter - jobsBefore;
  checks.record(
    "NATS CMS_JUDGE_JOBS published",
    jobsAfter !== null && jobsDelta >= runIds.length,
    `stream last_seq ${jobsBefore} -> ${String(jobsAfter)} (delta ${jobsDelta}, expected >= ${runIds.length})`,
  );
  const consumer = after.consumer;
  const ackFloor = consumer?.ack_floor?.stream_seq ?? null;
  const delivered = consumer?.delivered?.stream_seq ?? null;
  const consumedOk =
    consumer !== null &&
    ackFloor !== null &&
    delivered !== null &&
    jobsAfter !== null &&
    ackFloor >= jobsAfter &&
    delivered >= jobsAfter &&
    Number(consumer.num_ack_pending) === 0 &&
    Number(consumer.num_pending) === 0;
  checks.record(
    "NATS CMS_JUDGE_JOBS consumed",
    consumedOk,
    consumer === null
      ? `consumer judge-workers missing (${after.consumer_error ?? "unknown"})`
      : `judge-workers delivered ${String(delivered)}, ack_floor ${String(ackFloor)}, ` +
        `pending ${String(consumer.num_pending)}, ack_pending ${String(consumer.num_ack_pending)}, ` +
        `redelivered ${String(consumer.num_redelivered)}`,
  );
  const eventsBefore = before.events.state?.last_seq ?? 0;
  const eventsAfter = after.events.state?.last_seq ?? null;
  const eventsDelta = eventsAfter === null ? 0 : eventsAfter - eventsBefore;
  const subjects = after.events.state?.subjects;
  const subjectCounts = runIds.map((runId) =>
    subjects === undefined ? null : (subjects[`cms.judge.events.submission.${runId}`] ?? 0),
  );
  const subjectsKnown = subjects !== undefined;
  const perRunOk = !subjectsKnown || subjectCounts.every((count) => (count ?? 0) >= 4);
  const emittedOk =
    after.events.error === null &&
    eventsAfter !== null &&
    eventsDelta >= runIds.length * 4 &&
    perRunOk;
  checks.record(
    "NATS CMS_JUDGE_EVENTS emitted",
    emittedOk,
    `stream last_seq ${eventsBefore} -> ${String(eventsAfter)} (delta ${eventsDelta}, expected >= ${runIds.length * 4}); ` +
      (subjectsKnown
        ? `per-run subject counts [${subjectCounts.map((count) => String(count)).join(", ")}]`
        : "stream state omitted per-subject counts"),
  );
}

async function run(): Promise<number> {
  requireDocker();
  requireCommand("curl");
  const checks = new Checks();
  const outDir = scratchDir("stack-proof");
  mkdirSync(outDir, { recursive: true });
  const session = GatewaySession.login(PROOF_EMAIL, proofPassword());
  const stamp = new Date().toISOString();
  const runs: RunEvidence[] = [];
  try {
    const detail = session.request("GET", `/api/v1/tasks/${encodeURIComponent(TASK_SLUG)}`);
    checks.record(
      "gateway task detail",
      detail.status === 200 && asRecord(detail.json).slug === TASK_SLUG,
      `HTTP ${detail.status}, slug ${String(asRecord(detail.json).slug)}`,
    );
    const before = fetchNatsStatus();
    writeFileSync(join(outDir, "nats-before.json"), JSON.stringify(before, null, 2));
    for (const language of TASK_LANGUAGES) {
      const source = SOLUTIONS[language] ?? "";
      const acceptedResponse = postJson(
        session,
        "/api/v1/submissions",
        { task_slug: TASK_SLUG, language, source },
        `w17-proof-${stamp}-${language}`,
      );
      const acceptedJson = asRecord(acceptedResponse.json);
      const accepted: Accepted = {
        submission_id: String(acceptedJson.submission_id ?? ""),
        run_id: String(acceptedJson.run_id ?? ""),
        stream_url: String(acceptedJson.stream_url ?? ""),
      };
      const acceptedOk =
        acceptedResponse.status === 201 &&
        accepted.submission_id !== "" &&
        accepted.run_id !== "" &&
        accepted.stream_url !== "";
      checks.record(
        `submit ${language}`,
        acceptedOk,
        `HTTP ${acceptedResponse.status} submission ${accepted.submission_id} run ${accepted.run_id} ` +
          `stream ${accepted.stream_url}`,
      );
      if (!acceptedOk) {
        continue;
      }
      const events = await collectEvents(session, accepted.stream_url, 180000);
      const status = session.request(
        "GET",
        `/api/v1/submissions/${encodeURIComponent(accepted.submission_id)}`,
      );
      const db = dbRunRow(accepted.submission_id);
      const evidence: RunEvidence = {
        language,
        accepted,
        events,
        sse: { endedBy: events.at(-1)?.event ?? "none", eventCount: events.length },
        status,
        db,
      };
      runs.push(evidence);
      writeFileSync(
        join(outDir, `sse-${language}.json`),
        JSON.stringify({ accepted, events }, null, 2),
      );
      writeFileSync(join(outDir, `status-${language}.json`), JSON.stringify(status.json ?? null, null, 2));
      writeFileSync(join(outDir, `db-${language}.json`), JSON.stringify(db, null, 2));
      assessSse(checks, evidence);
      assessStatus(checks, evidence);
      assessDatabase(checks, evidence);
    }
    const after = fetchNatsStatus();
    writeFileSync(join(outDir, "nats-after.json"), JSON.stringify(after, null, 2));
    assessNats(
      checks,
      before,
      after,
      runs.map((run) => run.accepted.run_id),
    );
    const brokerLogs = compose(["logs", "--no-color", "--since", stamp, "judge-broker"]);
    const runnerLogs = compose(["logs", "--no-color", "--since", stamp, "judge-runner"]);
    const brokerText = `${brokerLogs.stdout}${brokerLogs.stderr}`;
    const runnerText = `${runnerLogs.stdout}${runnerLogs.stderr}`;
    writeFileSync(join(outDir, "judge-broker.log"), brokerText);
    writeFileSync(join(outDir, "judge-runner.log"), runnerText);
    checks.record(
      "judge-broker and judge-runner logs captured",
      brokerLogs.exitCode === 0 &&
        runnerLogs.exitCode === 0 &&
        brokerText.trim() !== "" &&
        runnerText.trim() !== "",
      `judge-broker ${brokerText.length} bytes, judge-runner ${runnerText.length} bytes`,
    );
    writeFileSync(
      join(outDir, "results.json"),
      JSON.stringify({ checks: checks.rows, runs, outDir }, null, 2),
    );
  } finally {
    session.dispose();
  }
  console.log(`  evidence directory: ${outDir}`);
  return checks.finish("stack proof");
}

if (import.meta.main) {
  await main(run);
}
