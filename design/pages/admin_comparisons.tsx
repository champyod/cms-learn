import { useState } from "react";
import { endWhen, otherwise, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface ComparisonPairRow {
  left: string;
  right: string;
  window: number;
  shared: number;
  smaller: number;
  ratio: number;
  ratio_label: string;
}

export interface ComparisonsFixture {
  site_name: string;
  heading: string;
  lede: string;
  classroom_label: string;
  task_label: string;
  version_label: string;
  query_submit_label: string;
  pairs_heading: string;
  detail_heading: string;
  left_label: string;
  right_label: string;
  window_label: string;
  shared_label: string;
  smaller_label: string;
  ratio_label: string;
  meter_label: string;
  empty_label: string;
  prompt_label: string;
  detail_empty_label: string;
  classroom: string;
  task: string;
  version: string;
  has_query: boolean;
  has_pairs: boolean;
  has_error: boolean;
  error_message: string;
  action: string;
  pairs: ComparisonPairRow[];
}

export const comparisonsFixture: Record<Locale, ComparisonsFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ตรวจความคล้ายของคำตอบ",
    lede: "คู่คำตอบที่วัดจากหน้าต่างโทเคนในห้องเรียนและรุ่นโจทย์ที่เลือก",
    classroom_label: "รหัสห้องเรียน",
    task_label: "รหัสโจทย์",
    version_label: "เวอร์ชัน",
    query_submit_label: "อ่านรายการ",
    pairs_heading: "คู่ที่วัดได้",
    detail_heading: "รายละเอียดคู่ที่เลือก",
    left_label: "คำตอบซ้าย",
    right_label: "คำตอบขวา",
    window_label: "หน้าต่าง",
    shared_label: "โทเคนร่วม",
    smaller_label: "ขนาดเล็กกว่า",
    ratio_label: "สัดส่วน",
    meter_label: "มาตรความคล้าย",
    empty_label: "ยังไม่มีคู่ที่วัดได้สำหรับเงื่อนไขนี้",
    prompt_label: "ระบุรหัสห้องเรียน รหัสโจทย์ และเวอร์ชันเพื่ออ่านรายการ",
    detail_empty_label: "เลือกหนึ่งแถวเพื่อดูตัวเลขเทียบกัน",
    classroom: "c9f0f895-fb98-4c4b-8b0d-1a2b3c4d5e6f",
    task: "range-sum-query",
    version: "1",
    has_query: true,
    has_pairs: true,
    has_error: false,
    error_message: "",
    action: "/admin/comparisons",
    pairs: [
      {
        left: "8f14e45f-ceea-467a-9c1e-0f5a2b3c4d5e",
        right: "7b21c89d-11aa-4222-9c3d-112233445566",
        window: 25,
        shared: 42,
        smaller: 50,
        ratio: 84,
        ratio_label: "84%",
      },
      {
        left: "8f14e45f-ceea-467a-9c1e-0f5a2b3c4d5e",
        right: "3d44a01e-22bb-4333-8e4f-223344556677",
        window: 25,
        shared: 14,
        smaller: 40,
        ratio: 35,
        ratio_label: "35%",
      },
      {
        left: "7b21c89d-11aa-4222-9c3d-112233445566",
        right: "5e55b12f-33cc-4444-7f5a-334455667788",
        window: 25,
        shared: 6,
        smaller: 60,
        ratio: 10,
        ratio_label: "10%",
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "Comparisons",
    lede: "Submission pairs measured by shared token windows for one classroom and task version.",
    classroom_label: "Classroom id",
    task_label: "Task id",
    version_label: "Version",
    query_submit_label: "Load pairs",
    pairs_heading: "Measured pairs",
    detail_heading: "Selected pair",
    left_label: "Left submission",
    right_label: "Right submission",
    window_label: "Window",
    shared_label: "Shared",
    smaller_label: "Smaller",
    ratio_label: "Share",
    meter_label: "Overlap",
    empty_label: "No measured pairs for this classroom and task version yet.",
    prompt_label: "Enter a classroom id, task id, and version to load measured pairs.",
    detail_empty_label: "Select a row to inspect its exact counters.",
    classroom: "c9f0f895-fb98-4c4b-8b0d-1a2b3c4d5e6f",
    task: "range-sum-query",
    version: "1",
    has_query: true,
    has_pairs: true,
    has_error: false,
    error_message: "",
    action: "/admin/comparisons",
    pairs: [
      {
        left: "8f14e45f-ceea-467a-9c1e-0f5a2b3c4d5e",
        right: "7b21c89d-11aa-4222-9c3d-112233445566",
        window: 25,
        shared: 42,
        smaller: 50,
        ratio: 84,
        ratio_label: "84%",
      },
      {
        left: "8f14e45f-ceea-467a-9c1e-0f5a2b3c4d5e",
        right: "3d44a01e-22bb-4333-8e4f-223344556677",
        window: 25,
        shared: 14,
        smaller: 40,
        ratio: 35,
        ratio_label: "35%",
      },
      {
        left: "7b21c89d-11aa-4222-9c3d-112233445566",
        right: "5e55b12f-33cc-4444-7f5a-334455667788",
        window: 25,
        shared: 6,
        smaller: 60,
        ratio: 10,
        ratio_label: "10%",
      },
    ],
  },
};

const placeholderPair: ComparisonPairRow = {
  left: "",
  right: "",
  window: 0,
  shared: 0,
  smaller: 0,
  ratio: 0,
  ratio_label: "0%",
};

export function AdminComparisons({ mode, data }: { mode: Mode; data: ComparisonsFixture }) {
  const [selectedIndex, setSelectedIndex] = useState(0);
  const selected = data.pairs[selectedIndex] ?? null;

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="page-shell">
          <div className="page-head">
            <h1>{slot(mode, "heading", data.heading)}</h1>
            <p>{slot(mode, "lede", data.lede)}</p>
          </div>

          <form
            className="cell-query-bar"
            method="get"
            action={slot(mode, "action", data.action)}
            onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}
          >
            <PromptField
              mode={mode}
              name="classroom"
              label={slot(mode, "classroom_label", data.classroom_label)}
              defaultValue={slot(mode, "classroom", data.classroom)}
              isRequired
              className="cell-input-row"
            />
            <PromptField
              mode={mode}
              name="task"
              label={slot(mode, "task_label", data.task_label)}
              defaultValue={slot(mode, "task", data.task)}
              isRequired
              className="cell-input-row"
            />
            <PromptField
              mode={mode}
              name="version"
              label={slot(mode, "version_label", data.version_label)}
              defaultValue={slot(mode, "version", data.version)}
              isRequired
              className="cell-input-row"
            />
            <Button size="sm">{slot(mode, "query_submit_label", data.query_submit_label)}</Button>
          </form>

          {mode === "template" ? (
            <>
              {when(mode, "has_error")}
              <p className="cell-notice-slot text-error">{slot(mode, "error_message", data.error_message)}</p>
              {endWhen(mode)}
            </>
          ) : data.has_error ? (
            <p className="cell-notice-slot text-error">{data.error_message}</p>
          ) : null}

          <FluidBox label={slot(mode, "pairs_heading", data.pairs_heading)} staticBorder>
            {mode === "template" ? (
              <>
                {when(mode, "has_pairs")}
                <div className="overflow-x-auto">
                  <table className="data-table cell-table" divide-="horizontal">
                    <thead>
                      <tr>
                        <th>{slot(mode, "left_label", data.left_label)}</th>
                        <th>{slot(mode, "right_label", data.right_label)}</th>
                        <th className="num">{slot(mode, "window_label", data.window_label)}</th>
                        <th className="num">{slot(mode, "shared_label", data.shared_label)}</th>
                        <th className="num">{slot(mode, "smaller_label", data.smaller_label)}</th>
                        <th>{slot(mode, "meter_label", data.meter_label)}</th>
                        <th className="num">{slot(mode, "ratio_label", data.ratio_label)}</th>
                      </tr>
                    </thead>
                    <RepeatList
                      mode={mode}
                      tag="tbody"
                      alias="pair"
                      collection="pairs"
                      items={data.pairs}
                      placeholder={placeholderPair}
                    >
                      {(pair) => (
                        <tr>
                          <td className="cell-uuid">{slot(mode, "pair.left", pair.left)}</td>
                          <td className="cell-uuid">{slot(mode, "pair.right", pair.right)}</td>
                          <td className="num">{slot(mode, "pair.window", String(pair.window))}</td>
                          <td className="num">{slot(mode, "pair.shared", String(pair.shared))}</td>
                          <td className="num">{slot(mode, "pair.smaller", String(pair.smaller))}</td>
                          <td>
                            <span
                              is-="progress"
                              className="cell-meter"
                              style={{
                                ["--progress-value" as string]: slot(mode, "pair.ratio", String(pair.ratio)),
                                ["--progress-max" as string]: "100",
                              }}
                              aria-hidden="true"
                            />
                          </td>
                          <td className="num">{slot(mode, "pair.ratio_label", pair.ratio_label)}</td>
                        </tr>
                      )}
                    </RepeatList>
                  </table>
                </div>
                {otherwise(mode)}
                {when(mode, "has_query")}
                <p className="m-0 opacity-70">{slot(mode, "empty_label", data.empty_label)}</p>
                {otherwise(mode)}
                <p className="m-0 opacity-70">{slot(mode, "prompt_label", data.prompt_label)}</p>
                {endWhen(mode)}
                {endWhen(mode)}
              </>
            ) : data.has_pairs ? (
              <div className="overflow-x-auto">
                <table className="data-table cell-table" divide-="horizontal">
                  <thead>
                    <tr>
                      <th>{data.left_label}</th>
                      <th>{data.right_label}</th>
                      <th className="num">{data.window_label}</th>
                      <th className="num">{data.shared_label}</th>
                      <th className="num">{data.smaller_label}</th>
                      <th>{data.meter_label}</th>
                      <th className="num">{data.ratio_label}</th>
                    </tr>
                  </thead>
                  <tbody>
                    {data.pairs.map((pair, index) => (
                      <tr
                        key={`${pair.left}-${pair.right}`}
                        className={index === selectedIndex ? "is-selected" : undefined}
                        onClick={() => setSelectedIndex(index)}
                      >
                        <td className="cell-uuid">{pair.left}</td>
                        <td className="cell-uuid">{pair.right}</td>
                        <td className="num">{pair.window}</td>
                        <td className="num">{pair.shared}</td>
                        <td className="num">{pair.smaller}</td>
                        <td>
                          <span
                            is-="progress"
                            className="cell-meter"
                            style={{
                              ["--progress-value" as string]: String(pair.ratio),
                              ["--progress-max" as string]: "100",
                            }}
                            aria-hidden="true"
                          />
                        </td>
                        <td className="num">{pair.ratio_label}</td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            ) : (
              <p className="m-0 opacity-70">{data.has_query ? data.empty_label : data.prompt_label}</p>
            )}
          </FluidBox>

          {mode === "template" ? (
            <>
              {when(mode, "has_pairs")}
              <dl className="cell-pair-strip">
                <div className="cell-pair-cell">
                  <dt>{slot(mode, "left_label", data.left_label)}</dt>
                  <dd className="font-mono">{slot(mode, "selected.left", selected?.left ?? "")}</dd>
                </div>
                <div className="cell-pair-cell">
                  <dt>{slot(mode, "right_label", data.right_label)}</dt>
                  <dd className="font-mono">{slot(mode, "selected.right", selected?.right ?? "")}</dd>
                </div>
                <div className="cell-pair-cell">
                  <dt>
                    {slot(mode, "shared_label", data.shared_label)} / {slot(mode, "smaller_label", data.smaller_label)}
                  </dt>
                  <dd className="digits">
                    {slot(mode, "selected.shared", String(selected?.shared ?? 0))} /{" "}
                    {slot(mode, "selected.smaller", String(selected?.smaller ?? 0))}
                  </dd>
                </div>
                <div className="cell-pair-cell is-ratio">
                  <dt>{slot(mode, "ratio_label", data.ratio_label)}</dt>
                  <dd className="digits">{slot(mode, "selected.ratio_label", selected?.ratio_label ?? "0%")}</dd>
                </div>
              </dl>
              {otherwise(mode)}
              <p className="cell-meta-note">{slot(mode, "detail_empty_label", data.detail_empty_label)}</p>
              {endWhen(mode)}
            </>
          ) : selected !== null ? (
            <dl className="cell-pair-strip">
              <div className="cell-pair-cell">
                <dt>{data.left_label}</dt>
                <dd className="font-mono">{selected.left}</dd>
              </div>
              <div className="cell-pair-cell">
                <dt>{data.right_label}</dt>
                <dd className="font-mono">{selected.right}</dd>
              </div>
              <div className="cell-pair-cell">
                <dt>
                  {data.shared_label} / {data.smaller_label}
                </dt>
                <dd className="digits">
                  {selected.shared} / {selected.smaller}
                </dd>
              </div>
              <div className="cell-pair-cell is-ratio">
                <dt>{data.ratio_label}</dt>
                <dd className="digits">{selected.ratio_label}</dd>
              </div>
            </dl>
          ) : (
            <p className="cell-meta-note">{data.detail_empty_label}</p>
          )}
        </div>
      }
    />
  );
}
