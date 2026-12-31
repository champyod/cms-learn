import { useState } from "react";
import { slot, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { ClassroomHeader } from "../components/ClassroomHeader.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface ClassroomAssignmentRow {
  id: string;
  title: string;
  task_slug: string;
  task_title: string;
  due_at: string;
  state: "submitted" | "pending" | "overdue";
  state_label: string;
  score: number;
  max_score: number;
  score_text: string;
  is_graded: boolean;
}

export interface ClassroomAssignmentsFixture {
  site_name: string;
  classroom_id: string;
  classroom_name: string;
  role_label: string;
  table_heading: string;
  col_assignment: string;
  col_task: string;
  col_due: string;
  col_status: string;
  col_score: string;
  open_task_label: string;
  filter_all: string;
  filter_pending: string;
  filter_submitted: string;
  total_label: string;
  submitted_label: string;
  avg_label: string;
  assignments: ClassroomAssignmentRow[];
}

export const classroomAssignmentsFixture: Record<Locale, ClassroomAssignmentsFixture> = {
  th: {
    site_name: "CMS Learn",
    classroom_id: "mwit-posn-2026",
    classroom_name: "POSN ค่าย 1 — ห้อง A (2569)",
    role_label: "ผู้สอน",
    table_heading: "รายการงานที่มอบหมาย",
    col_assignment: "ชื่องาน",
    col_task: "โจทย์",
    col_due: "กำหนดส่ง",
    col_status: "สถานะ",
    col_score: "คะแนน",
    open_task_label: "เปิดโจทย์",
    filter_all: "ทั้งหมด",
    filter_pending: "ยังไม่ส่ง",
    filter_submitted: "ส่งแล้ว",
    total_label: "งานทั้งหมด",
    submitted_label: "ส่งแล้ว",
    avg_label: "คะแนนเฉลี่ย",
    assignments: [
      {
        id: "asg-1",
        title: "แบบฝึกที่ 1 — ผลรวมสะสม",
        task_slug: "range-sum-query",
        task_title: "ผลรวมของช่วงข้อมูล",
        due_at: "2027-01-05 23:59",
        state: "submitted",
        state_label: "ส่งแล้ว",
        score: 100,
        max_score: 100,
        score_text: "100 / 100",
        is_graded: true,
      },
      {
        id: "asg-2",
        title: "แบบฝึกที่ 2 — เส้นทางสั้นสุดในตาราง",
        task_slug: "grid-shortest-path",
        task_title: "เส้นทางสั้นที่สุดในตาราง",
        due_at: "2027-01-08 23:59",
        state: "pending",
        state_label: "รอส่ง",
        score: 0,
        max_score: 100,
        score_text: "ยังไม่ตรวจ",
        is_graded: false,
      },
      {
        id: "asg-3",
        title: "แบบฝึกที่ 0 — อุ่นเครื่อง I/O",
        task_slug: "two-numbers",
        task_title: "ผลรวมสองจำนวน",
        due_at: "2026-12-28 23:59",
        state: "overdue",
        state_label: "เลยกำหนด",
        score: 60,
        max_score: 100,
        score_text: "60 / 100",
        is_graded: true,
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    classroom_id: "mwit-posn-2026",
    classroom_name: "POSN Camp 1 — Section A (2026)",
    role_label: "Teacher",
    table_heading: "Assigned tasks",
    col_assignment: "Assignment",
    col_task: "Task",
    col_due: "Due",
    col_status: "Status",
    col_score: "Score",
    open_task_label: "Open task",
    filter_all: "All",
    filter_pending: "Pending",
    filter_submitted: "Submitted",
    total_label: "Total",
    submitted_label: "Submitted",
    avg_label: "Average",
    assignments: [
      {
        id: "asg-1",
        title: "Drill 1 — Prefix sums",
        task_slug: "range-sum-query",
        task_title: "Range Sum Query",
        due_at: "2027-01-05 23:59",
        state: "submitted",
        state_label: "Submitted",
        score: 100,
        max_score: 100,
        score_text: "100 / 100",
        is_graded: true,
      },
      {
        id: "asg-2",
        title: "Drill 2 — Grid BFS",
        task_slug: "grid-shortest-path",
        task_title: "Shortest Path in a Grid",
        due_at: "2027-01-08 23:59",
        state: "pending",
        state_label: "Pending",
        score: 0,
        max_score: 100,
        score_text: "Not graded",
        is_graded: false,
      },
      {
        id: "asg-3",
        title: "Drill 0 — I/O warm-up",
        task_slug: "two-numbers",
        task_title: "Two Numbers",
        due_at: "2026-12-28 23:59",
        state: "overdue",
        state_label: "Overdue",
        score: 60,
        max_score: 100,
        score_text: "60 / 100",
        is_graded: true,
      },
    ],
  },
};

function statusTone(state: string): string {
  if (state === "submitted") return "is-ok";
  if (state === "pending") return "is-warn";
  return "is-bad";
}

const placeholderAssignment: ClassroomAssignmentRow = {
  id: "a",
  title: "",
  task_slug: "range-sum-query",
  task_title: "",
  due_at: "",
  state: "pending",
  state_label: "",
  score: 0,
  max_score: 0,
  score_text: "",
  is_graded: false,
};

export function ClassroomAssignments({ mode, data }: { mode: Mode; data: ClassroomAssignmentsFixture }) {
  const [filter, setFilter] = useState<"all" | "pending" | "submitted">("all");
  const visible = mode === "template"
    ? data.assignments
    : data.assignments.filter((row) => {
        if (filter === "pending") return row.state !== "submitted";
        if (filter === "submitted") return row.state === "submitted";
        return true;
      });
  const submittedCount = data.assignments.filter((row) => row.state === "submitted").length;
  const gradedRows = data.assignments.filter((row) => row.is_graded && row.max_score > 0);
  const avgPercent = gradedRows.length > 0
    ? Math.round(
        gradedRows.reduce((sum, row) => sum + (row.score * 100) / row.max_score, 0) /
          gradedRows.length,
      )
    : 0;

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.classroom_name}
      body={
        <div className="page-shell">
          <ClassroomHeader
            mode={mode}
            classroom_id={data.classroom_id}
            classroom_name={data.classroom_name}
            role_label={data.role_label}
            active="assignments"
          />

          <div className="cls-toolbar">
            <dl className="cell-rule-facts cls-inline-facts digits">
              <div className="cell-rule-fact">
                <dt>{slot(mode, "total_label", data.total_label)}</dt>
                <dd>{data.assignments.length}</dd>
              </div>
              <div className="cell-rule-fact">
                <dt>{slot(mode, "submitted_label", data.submitted_label)}</dt>
                <dd>{submittedCount}</dd>
              </div>
              <div className="cell-rule-fact">
                <dt>{slot(mode, "avg_label", data.avg_label)}</dt>
                <dd>{avgPercent}%</dd>
              </div>
            </dl>

            {mode === "design" && (
              <div className="cls-filter-pills" role="group" aria-label="Filter assignments">
                <button
                  type="button"
                  className={filter === "all" ? "task-mini-btn is-accent" : "task-mini-btn"}
                  onClick={() => setFilter("all")}
                >
                  {data.filter_all}
                </button>
                <button
                  type="button"
                  className={filter === "pending" ? "task-mini-btn is-accent" : "task-mini-btn"}
                  onClick={() => setFilter("pending")}
                >
                  {data.filter_pending}
                </button>
                <button
                  type="button"
                  className={filter === "submitted" ? "task-mini-btn is-accent" : "task-mini-btn"}
                  onClick={() => setFilter("submitted")}
                >
                  {data.filter_submitted}
                </button>
              </div>
            )}
          </div>

          <FluidBox label={slot(mode, "table_heading", data.table_heading)} staticBorder>
            <div className="table-wrap">
              <table className="data-table cell-table">
                <thead>
                  <tr>
                    <th scope="col">{slot(mode, "col_assignment", data.col_assignment)}</th>
                    <th scope="col">{slot(mode, "col_task", data.col_task)}</th>
                    <th scope="col">{slot(mode, "col_due", data.col_due)}</th>
                    <th scope="col">{slot(mode, "col_status", data.col_status)}</th>
                    <th scope="col" className="num">{slot(mode, "col_score", data.col_score)}</th>
                  </tr>
                </thead>
                <RepeatList
                  mode={mode}
                  tag="tbody"
                  alias="assignment"
                  collection="assignments"
                  items={visible}
                  placeholder={placeholderAssignment}
                >
                  {(row) => (
                    <tr>
                      <td>{slot(mode, "assignment.title", row.title)}</td>
                      <td>
                        <a
                          href={"/tasks/" + slot(mode, "assignment.task_slug", row.task_slug)}
                          className="link link-hover"
                        >
                          {slot(mode, "assignment.task_title", row.task_title)}
                        </a>
                      </td>
                      <td className="digits">{slot(mode, "assignment.due_at", row.due_at)}</td>
                      <td>
                        <span is-="badge" cap-="round" className={"verify-badge " + statusTone(row.state)}>
                          {slot(mode, "assignment.state_label", row.state_label)}
                        </span>
                      </td>
                      <td className="num">{slot(mode, "assignment.score_text", row.score_text)}</td>
                    </tr>
                  )}
                </RepeatList>
              </table>
            </div>
          </FluidBox>
        </div>
      }
    />
  );
}
