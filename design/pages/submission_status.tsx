import { useState } from "react";
import { slot, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { Button } from "../components/Button.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface SubmissionTestRow {
  index: number;
  verdict: "ok" | "wrong_answer" | "time_limit_exceeded" | "memory_limit_exceeded" | "runtime_error";
  verdict_label: string;
  time_ms: number;
  memory_kb: number;
  checker_note: string;
}

export interface SubmissionSubtaskRow {
  id: string;
  title: string;
  earned: number;
  max: number;
  percent: number;
  verdict: "ok" | "partially_correct" | "wrong_answer";
  verdict_label: string;
  tests: SubmissionTestRow[];
}

export interface SubmissionRunHistoryRow {
  id: string;
  run_number: number;
  reason: string;
  verdict_label: string;
  score_text: string;
  created_at: string;
}

export interface SubmissionStatusFixture {
  site_name: string;
  heading: string;
  submission_id: string;
  task_slug: string;
  task_title: string;
  state_label: string;
  verdict: "ok" | "partially_correct" | "wrong_answer" | "pending";
  verdict_label: string;
  score: number;
  max_score: number;
  language_label: string;
  max_time_ms: number;
  max_memory_mb: number;
  submitted_at: string;
  back_task_label: string;
  back_bank_label: string;
  score_label: string;
  time_label: string;
  memory_label: string;
  language_heading: string;
  submitted_label: string;
  subtasks_heading: string;
  col_test: string;
  col_verdict: string;
  col_time: string;
  col_memory: string;
  col_note: string;
  compiler_heading: string;
  compiler_output: string;
  history_heading: string;
  subtasks: SubmissionSubtaskRow[];
  run_history: SubmissionRunHistoryRow[];
}

export const submissionStatusFixture: Record<Locale, SubmissionStatusFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ผลการส่งคำตอบ",
    submission_id: "0195b8c2-4a7e-7c90-9f1a-00000000042a",
    task_slug: "range-sum-query",
    task_title: "ผลรวมของช่วงข้อมูล",
    state_label: "ตรวจเสร็จแล้ว",
    verdict: "partially_correct",
    verdict_label: "ถูกบางส่วน",
    score: 60,
    max_score: 100,
    language_label: "C++20 (g++)",
    max_time_ms: 412,
    max_memory_mb: 18.4,
    submitted_at: "2026-12-31 15:42 UTC",
    back_task_label: "กลับไปแก้ไขโจทย์นี้",
    back_bank_label: "แบบฝึกหัดทั้งหมด",
    score_label: "คะแนน",
    time_label: "เวลาสูงสุด",
    memory_label: "หน่วยความจำสูงสุด",
    language_heading: "ภาษา",
    submitted_label: "ส่งเมื่อ",
    subtasks_heading: "ผลตรวจแยกตามกลุ่มทดสอบ",
    col_test: "กรณี",
    col_verdict: "ผล",
    col_time: "เวลา (ms)",
    col_memory: "หน่วยความจำ (KB)",
    col_note: "หมายเหตุตัวตรวจ",
    compiler_heading: "ข้อความจากคอมไพเลอร์",
    compiler_output: "g++ -std=gnu++20 -O2 -pipe -static -o solution solution.cpp\n0 errors, 1 warning: unused variable 'tmp' [-Wunused-variable]",
    history_heading: "ประวัติการตรวจซ้ำ",
    subtasks: [
      {
        id: "st-1",
        title: "Subtask 1 — n, q <= 1,000",
        earned: 60,
        max: 60,
        percent: 100,
        verdict: "ok",
        verdict_label: "ผ่าน",
        tests: [
          { index: 1, verdict: "ok", verdict_label: "ผ่าน", time_ms: 8, memory_kb: 3240, checker_note: "ok 2 lines" },
          { index: 2, verdict: "ok", verdict_label: "ผ่าน", time_ms: 14, memory_kb: 3320, checker_note: "ok 50 lines" },
          { index: 3, verdict: "ok", verdict_label: "ผ่าน", time_ms: 29, memory_kb: 3412, checker_note: "ok 1000 lines" },
        ],
      },
      {
        id: "st-2",
        title: "Subtask 2 — n, q <= 200,000",
        earned: 0,
        max: 40,
        percent: 0,
        verdict: "wrong_answer",
        verdict_label: "คำตอบผิด",
        tests: [
          { index: 4, verdict: "ok", verdict_label: "ผ่าน", time_ms: 412, memory_kb: 18840, checker_note: "ok 200000 lines" },
          { index: 5, verdict: "wrong_answer", verdict_label: "คำตอบผิด", time_ms: 398, memory_kb: 18812, checker_note: "wrong answer 1st numbers differ - expected: '3000000000', found: '-1294967296'" },
          { index: 6, verdict: "time_limit_exceeded", verdict_label: "เกินเวลาจำกัด", time_ms: 1000, memory_kb: 18796, checker_note: "limit exceeded" },
        ],
      },
    ],
    run_history: [
      { id: "r-2", run_number: 2, reason: "Rejudge after constraint update", verdict_label: "ถูกบางส่วน", score_text: "60 / 100", created_at: "2026-12-31 15:48 UTC" },
      { id: "r-1", run_number: 1, reason: "Initial submission", verdict_label: "ถูกบางส่วน", score_text: "60 / 100", created_at: "2026-12-31 15:42 UTC" },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "Submission result",
    submission_id: "0195b8c2-4a7e-7c90-9f1a-00000000042a",
    task_slug: "range-sum-query",
    task_title: "Range Sum Query",
    state_label: "Finished",
    verdict: "partially_correct",
    verdict_label: "Partially correct",
    score: 60,
    max_score: 100,
    language_label: "C++20 (g++)",
    max_time_ms: 412,
    max_memory_mb: 18.4,
    submitted_at: "2026-12-31 15:42 UTC",
    back_task_label: "Return to task",
    back_bank_label: "All tasks",
    score_label: "Score",
    time_label: "Max time",
    memory_label: "Max memory",
    language_heading: "Language",
    submitted_label: "Submitted",
    subtasks_heading: "Subtask breakdown",
    col_test: "Test",
    col_verdict: "Verdict",
    col_time: "Time (ms)",
    col_memory: "Memory (KB)",
    col_note: "Checker note",
    compiler_heading: "Compiler output",
    compiler_output: "g++ -std=gnu++20 -O2 -pipe -static -o solution solution.cpp\n0 errors, 1 warning: unused variable 'tmp' [-Wunused-variable]",
    history_heading: "Run history",
    subtasks: [
      {
        id: "st-1",
        title: "Subtask 1 — n, q <= 1,000",
        earned: 60,
        max: 60,
        percent: 100,
        verdict: "ok",
        verdict_label: "Accepted",
        tests: [
          { index: 1, verdict: "ok", verdict_label: "Accepted", time_ms: 8, memory_kb: 3240, checker_note: "ok 2 lines" },
          { index: 2, verdict: "ok", verdict_label: "Accepted", time_ms: 14, memory_kb: 3320, checker_note: "ok 50 lines" },
          { index: 3, verdict: "ok", verdict_label: "Accepted", time_ms: 29, memory_kb: 3412, checker_note: "ok 1000 lines" },
        ],
      },
      {
        id: "st-2",
        title: "Subtask 2 — n, q <= 200,000",
        earned: 0,
        max: 40,
        percent: 0,
        verdict: "wrong_answer",
        verdict_label: "Wrong answer",
        tests: [
          { index: 4, verdict: "ok", verdict_label: "Accepted", time_ms: 412, memory_kb: 18840, checker_note: "ok 200000 lines" },
          { index: 5, verdict: "wrong_answer", verdict_label: "Wrong answer", time_ms: 398, memory_kb: 18812, checker_note: "wrong answer 1st numbers differ - expected: '3000000000', found: '-1294967296'" },
          { index: 6, verdict: "time_limit_exceeded", verdict_label: "Time limit exceeded", time_ms: 1000, memory_kb: 18796, checker_note: "limit exceeded" },
        ],
      },
    ],
    run_history: [
      { id: "r-2", run_number: 2, reason: "Rejudge after constraint update", verdict_label: "Partially correct", score_text: "60 / 100", created_at: "2026-12-31 15:48 UTC" },
      { id: "r-1", run_number: 1, reason: "Initial submission", verdict_label: "Partially correct", score_text: "60 / 100", created_at: "2026-12-31 15:42 UTC" },
    ],
  },
};

function verdictTone(verdict: string): string {
  if (verdict === "ok") return "is-ok";
  if (verdict === "partially_correct" || verdict === "time_limit_exceeded" || verdict === "pending") {
    return "is-warn";
  }
  return "is-bad";
}

function boxTone(verdict: string): string {
  if (verdict === "ok") return "is-ok";
  if (verdict === "partially_correct" || verdict === "pending") return "is-warn";
  return "is-danger";
}

const placeholderTest: SubmissionTestRow = {
  index: 0,
  verdict: "ok",
  verdict_label: "",
  time_ms: 0,
  memory_kb: 0,
  checker_note: "",
};

export function SubmissionStatus({ mode, data }: { mode: Mode; data: SubmissionStatusFixture }) {
  const [selectedRun, setSelectedRun] = useState<string>(data.run_history[0]?.id ?? "");

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="page-shell">
          <div className="sub-head">
            <div className="sub-head-copy">
              <div className="sub-breadcrumb">
                <a href="/tasks">{slot(mode, "back_bank_label", data.back_bank_label)}</a>
                <span aria-hidden="true">/</span>
                <a href={"/tasks/" + slot(mode, "task_slug", data.task_slug)}>
                  {slot(mode, "task_title", data.task_title)}
                </a>
                <span aria-hidden="true">/</span>
                <span className="digits text-muted">{slot(mode, "submission_id", data.submission_id.slice(0, 8))}</span>
              </div>
              <div className="sub-title-row">
                <h1>{slot(mode, "heading", data.heading)}</h1>
                <span is-="badge" cap-="round" className={"verify-badge " + verdictTone(data.verdict)}>
                  {slot(mode, "verdict_label", data.verdict_label)}
                </span>
                <span className="tag-chip">{slot(mode, "state_label", data.state_label)}</span>
              </div>
            </div>

            <div className="sub-head-actions">
              <Button variant="primary" size="sm" href={"/tasks/" + slot(mode, "task_slug", data.task_slug)}>
                {slot(mode, "back_task_label", data.back_task_label)}
              </Button>
            </div>
          </div>

          <dl className="sub-kpi-strip digits">
            <div className="sub-kpi-cell is-score">
              <dt>{slot(mode, "score_label", data.score_label)}</dt>
              <dd>
                {slot(mode, "score", String(data.score))}
                <span className="sub-kpi-denom"> / {slot(mode, "max_score", String(data.max_score))}</span>
              </dd>
            </div>
            <div className="sub-kpi-cell">
              <dt>{slot(mode, "time_label", data.time_label)}</dt>
              <dd>{slot(mode, "max_time_ms", String(data.max_time_ms))} ms</dd>
            </div>
            <div className="sub-kpi-cell">
              <dt>{slot(mode, "memory_label", data.memory_label)}</dt>
              <dd>{slot(mode, "max_memory_mb", String(data.max_memory_mb))} MB</dd>
            </div>
            <div className="sub-kpi-cell">
              <dt>{slot(mode, "language_heading", data.language_heading)}</dt>
              <dd>{slot(mode, "language_label", data.language_label)}</dd>
            </div>
            <div className="sub-kpi-cell">
              <dt>{slot(mode, "submitted_label", data.submitted_label)}</dt>
              <dd>{slot(mode, "submitted_at", data.submitted_at)}</dd>
            </div>
          </dl>

          <section
            id="verdict-panel"
            className="sub-section"
            data-stream={"/submissions/" + data.submission_id + "/stream"}
          >
            <div className="sub-section-head">
              <h2>{slot(mode, "subtasks_heading", data.subtasks_heading)}</h2>
              <span className="digits text-muted">
                {slot(mode, "score", String(data.score))}/{slot(mode, "max_score", String(data.max_score))}
              </span>
            </div>

            {mode === "template" ? (
              <div box-="square" className={"fluid-box " + boxTone(data.verdict)}>
                <div className="fluid-box-content table-wrap">
                  <table className="data-table cell-table">
                    <thead>
                      <tr>
                        <th scope="col">{slot(mode, "col_test", data.col_test)}</th>
                        <th scope="col">{slot(mode, "col_verdict", data.col_verdict)}</th>
                        <th scope="col" className="num">{slot(mode, "col_time", data.col_time)}</th>
                        <th scope="col" className="num">{slot(mode, "col_memory", data.col_memory)}</th>
                      </tr>
                    </thead>
                    <RepeatList
                      mode={mode}
                      tag="tbody"
                      alias="test"
                      collection="tests"
                      items={data.subtasks[0]?.tests ?? [placeholderTest]}
                      placeholder={placeholderTest}
                    >
                      {(test) => (
                        <tr>
                          <td className="digits">{slot(mode, "test.index", String(test.index))}</td>
                          <td>{slot(mode, "test.verdict", test.verdict_label)}</td>
                          <td className="num">{slot(mode, "test.time_ms", String(test.time_ms))}</td>
                          <td className="num">{slot(mode, "test.memory_kb", String(test.memory_kb))}</td>
                        </tr>
                      )}
                    </RepeatList>
                  </table>
                </div>
              </div>
            ) : (
              <div className="cell-stack">
                {data.subtasks.map((subtask, idx) => (
                  <details
                    key={subtask.id}
                    open={idx === 1 || subtask.verdict !== "ok"}
                    className={"sub-subtask " + boxTone(subtask.verdict)}
                  >
                    <summary className="sub-subtask-summary">
                      <span className="sub-subtask-title">{subtask.title}</span>
                      <span className="sub-subtask-meta digits">
                        <span className="sub-meter-track" aria-hidden="true">
                          <span
                            className={"sub-meter-fill " + verdictTone(subtask.verdict)}
                            style={{ width: `${subtask.percent}%` }}
                          />
                        </span>
                        <span>{subtask.earned}/{subtask.max}</span>
                        <span is-="badge" cap-="round" className={"verify-badge " + verdictTone(subtask.verdict)}>
                          {subtask.verdict_label}
                        </span>
                      </span>
                    </summary>
                    <div className="table-wrap sub-table-wrap">
                      <table className="data-table cell-table">
                        <thead>
                          <tr>
                            <th scope="col">{data.col_test}</th>
                            <th scope="col">{data.col_verdict}</th>
                            <th scope="col" className="num">{data.col_time}</th>
                            <th scope="col" className="num">{data.col_memory}</th>
                            <th scope="col">{data.col_note}</th>
                          </tr>
                        </thead>
                        <tbody>
                          {subtask.tests.map((test) => (
                            <tr key={test.index}>
                              <td className="digits">#{test.index}</td>
                              <td>
                                <span is-="badge" cap-="round" className={"verify-badge " + verdictTone(test.verdict)}>
                                  {test.verdict_label}
                                </span>
                              </td>
                              <td className="num">{test.time_ms}</td>
                              <td className="num">{test.memory_kb}</td>
                              <td className="sub-checker-note">{test.checker_note}</td>
                            </tr>
                          ))}
                        </tbody>
                      </table>
                    </div>
                  </details>
                ))}
              </div>
            )}
          </section>

          <div className="sub-bottom-grid">
            <details is-="accordion" open className="sub-drawer">
              <summary>{slot(mode, "compiler_heading", data.compiler_heading)}</summary>
              <pre className="sub-compiler-pre">{slot(mode, "compiler_output", data.compiler_output)}</pre>
            </details>

            <details is-="accordion" open className="sub-drawer">
              <summary>{slot(mode, "history_heading", data.history_heading)}</summary>
              <ul className="sub-history-list">
                {data.run_history.map((run) => (
                  <li
                    key={run.id}
                    className={selectedRun === run.id ? "sub-history-row is-selected" : "sub-history-row"}
                    onClick={mode === "design" ? () => setSelectedRun(run.id) : undefined}
                  >
                    <span className="digits font-bold">Run #{run.run_number}</span>
                    <span className="text-muted">{run.reason}</span>
                    <span className="digits">{run.score_text}</span>
                    <span className="digits text-muted">{run.created_at}</span>
                  </li>
                ))}
              </ul>
            </details>
          </div>
        </div>
      }
    />
  );
}
