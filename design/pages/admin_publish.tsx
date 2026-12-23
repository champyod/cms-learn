import { endWhen, slot, when, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface PublishFixture {
  site_name: string;
  heading: string;
  lede: string;
  facts_heading: string;
  form_heading: string;
  capability_label: string;
  capability_value: string;
  effect_label: string;
  effect_value: string;
  task_id_label: string;
  task_version_label: string;
  job_id_label: string;
  submit_label: string;
  notice: string;
  has_notice: boolean;
  message: string;
  has_message: boolean;
  action: string;
  csrf_token: string;
  back_href: string;
  back_label: string;
  approve_href: string;
  approve_label: string;
}

export const publishFixture: Record<Locale, PublishFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "เผยแพร่โจทย์",
    lede: "ย้ายผลลัพธ์จากงานสร้างที่ผ่านการรับรองแล้วเข้าสู่โจทย์รุ่นที่ระบุ",
    facts_heading: "เงื่อนไขก่อนเผยแพร่",
    form_heading: "ข้อมูลที่จะเผยแพร่",
    capability_label: "สิทธิ์ที่ต้องมี",
    capability_value: "content:publish",
    effect_label: "ผลของคำสั่ง",
    effect_value: "บันทึกสถานะโจทย์เป็น published จากงานสร้างที่เลือก และลงบันทึกตรวจสอบ",
    task_id_label: "รหัสโจทย์",
    task_version_label: "เวอร์ชัน",
    job_id_label: "รหัสงาน",
    submit_label: "เผยแพร่โจทย์",
    notice: "",
    has_notice: false,
    message: "",
    has_message: false,
    action: "/admin/publish",
    csrf_token: "0f8c1a5e7b9d4c2a",
    back_href: "/admin/generate",
    back_label: "กลับไปหน้าสร้างโจทย์",
    approve_href: "/admin/approve-task",
    approve_label: "อนุมัติโจทย์ที่สร้าง",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Publish a task",
    lede: "Move a certified generation job into the task version it belongs to.",
    facts_heading: "Preconditions",
    form_heading: "Release target",
    capability_label: "Required capability",
    capability_value: "content:publish",
    effect_label: "Effect",
    effect_value: "Publishes the task version from the chosen generation job and records an audit row.",
    task_id_label: "Task id",
    task_version_label: "Version",
    job_id_label: "Job id",
    submit_label: "Publish task",
    notice: "",
    has_notice: false,
    message: "",
    has_message: false,
    action: "/admin/publish",
    csrf_token: "0f8c1a5e7b9d4c2a",
    back_href: "/admin/generate",
    back_label: "Back to generation jobs",
    approve_href: "/admin/approve-task",
    approve_label: "Approve a generated task",
  },
};

export function AdminPublish({ mode, data }: { mode: Mode; data: PublishFixture }) {
  const noSubmit = mode === "template" ? undefined : (event: React.FormEvent) => event.preventDefault();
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

          {mode === "template" ? (
            <>
              {when(mode, "has_notice")}
              <p className="cell-notice-slot text-success">{slot(mode, "notice", data.notice)}</p>
              {endWhen(mode)}
              {when(mode, "has_message")}
              <p className="cell-notice-slot text-error">{slot(mode, "message", data.message)}</p>
              {endWhen(mode)}
            </>
          ) : (
            <>
              {data.has_notice ? <p className="cell-notice-slot text-success">{data.notice}</p> : null}
              {data.has_message ? <p className="cell-notice-slot text-error">{data.message}</p> : null}
            </>
          )}

          <nav className="cell-stepper" aria-label="Release sequence">
            <a className="cell-step-link is-done" href={slot(mode, "approve_href", data.approve_href)}>
              <span className="cell-step-num digits">1</span>
              <span>{slot(mode, "approve_label", data.approve_label)}</span>
            </a>
            <div is-="separator" className="cell-step-sep" />
            <span className="cell-step-link is-active" aria-current="step">
              <span className="cell-step-num digits">2</span>
              <span>{slot(mode, "heading", data.heading)}</span>
            </span>
          </nav>

          <div className="cell-step-column">
            <FluidBox label={slot(mode, "form_heading", data.form_heading)} staticBorder>
              <form
                className="cell-stack"
                method="post"
                action={slot(mode, "action", data.action)}
                onSubmit={noSubmit}
              >
                <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                <div className="cell-publish-fields">
                  <PromptField
                    mode={mode}
                    name="task_id"
                    label={slot(mode, "task_id_label", data.task_id_label)}
                    isRequired
                    className="cell-input-row"
                  />
                  <PromptField
                    mode={mode}
                    name="task_version"
                    label={slot(mode, "task_version_label", data.task_version_label)}
                    isRequired
                    className="cell-input-row"
                  />
                  <PromptField
                    mode={mode}
                    name="job_id"
                    label={slot(mode, "job_id_label", data.job_id_label)}
                    isRequired
                    className="cell-input-row"
                  />
                </div>
                <div is-="separator" cap-="bisect" className="accent-separator" />
                <details is-="accordion" className="cell-accordion" open={mode === "template" ? undefined : true}>
                  <summary>{slot(mode, "facts_heading", data.facts_heading)}</summary>
                  <ul marker-="round-tree" className="m-0">
                    <li>
                      {slot(mode, "capability_label", data.capability_label)}:{" "}
                      <span is-="badge" cap-="slant-top" variant-="background2">
                        {slot(mode, "capability_value", data.capability_value)}
                      </span>
                    </li>
                    <li>{slot(mode, "effect_value", data.effect_value)}</li>
                  </ul>
                </details>
                <div className="cell-bar-footer">
                  <Button variant="outline" size="sm" href={slot(mode, "back_href", data.back_href)}>
                    {slot(mode, "back_label", data.back_label)}
                  </Button>
                  <Button size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                </div>
              </form>
            </FluidBox>
          </div>
        </div>
      }
    />
  );
}
