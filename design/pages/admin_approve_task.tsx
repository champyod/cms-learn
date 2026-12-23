import { endWhen, slot, when, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface ApproveTaskFixture {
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
  submit_label: string;
  notice: string;
  has_notice: boolean;
  message: string;
  has_message: boolean;
  action: string;
  csrf_token: string;
  publish_href: string;
  publish_label: string;
}

export const approveTaskFixture: Record<Locale, ApproveTaskFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "อนุมัติโจทย์ที่สร้าง",
    lede: "บันทึกการอนุมัติสำหรับโจทย์ที่สร้างด้วยระบบก่อนเปิดเผยแพร่",
    facts_heading: "เงื่อนไขการอนุมัติ",
    form_heading: "โจทย์ที่จะอนุมัติ",
    capability_label: "สิทธิ์ที่ต้องมี",
    capability_value: "user:approve",
    effect_label: "ผลของคำสั่ง",
    effect_value: "บันทึกผู้อนุมัติและเวลาลงในแถวของโจทย์ origin = ai และลงบันทึกตรวจสอบ",
    task_id_label: "รหัสโจทย์",
    task_version_label: "เวอร์ชัน",
    submit_label: "อนุมัติโจทย์",
    notice: "",
    has_notice: false,
    message: "",
    has_message: false,
    action: "/admin/approve-task",
    csrf_token: "0f8c1a5e7b9d4c2a",
    publish_href: "/admin/publish",
    publish_label: "ไปหน้าเผยแพร่โจทย์",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Approve a generated task",
    lede: "Record an administrator approval for a generated task before publishing.",
    facts_heading: "Approval rule",
    form_heading: "Task target",
    capability_label: "Required capability",
    capability_value: "user:approve",
    effect_label: "Effect",
    effect_value: "Writes the approver and timestamp on the origin = ai task row and records an audit row.",
    task_id_label: "Task id",
    task_version_label: "Version",
    submit_label: "Approve task",
    notice: "",
    has_notice: false,
    message: "",
    has_message: false,
    action: "/admin/approve-task",
    csrf_token: "0f8c1a5e7b9d4c2a",
    publish_href: "/admin/publish",
    publish_label: "Go to publish",
  },
};

export function AdminApproveTask({ mode, data }: { mode: Mode; data: ApproveTaskFixture }) {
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
            <span className="cell-step-link is-active" aria-current="step">
              <span className="cell-step-num digits">1</span>
              <span>{slot(mode, "heading", data.heading)}</span>
            </span>
            <div is-="separator" className="cell-step-sep" />
            <a className="cell-step-link" href={slot(mode, "publish_href", data.publish_href)}>
              <span className="cell-step-num digits">2</span>
              <span>{slot(mode, "publish_label", data.publish_label)}</span>
            </a>
          </nav>

          <div className="auth-solo is-canon">
            <div box-="double" shear-="top" className="fluid-box">
              <div className="fluid-box-header">
                <span is-="badge" cap-="triangle" variant-="foreground0" className="edge-badge">
                  {slot(mode, "form_heading", data.form_heading)}
                </span>
              </div>
              <div className="fluid-box-content cell-stack">
                <blockquote className="m-0">
                  <p className="m-0">{slot(mode, "effect_value", data.effect_value)}</p>
                </blockquote>
                <div className="cell-rule-fact">
                  <span className="opacity-70">{slot(mode, "capability_label", data.capability_label)}</span>
                  <span is-="badge" cap-="triangle" variant-="background2">
                    {slot(mode, "capability_value", data.capability_value)}
                  </span>
                </div>
                <div is-="separator" cap-="bisect" className="accent-separator" />
                <form
                  className="cell-stack"
                  method="post"
                  action={slot(mode, "action", data.action)}
                  onSubmit={noSubmit}
                >
                  <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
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
                  <div className="cell-bar-footer">
                    <Button variant="outline" size="sm" href={slot(mode, "publish_href", data.publish_href)}>
                      {slot(mode, "publish_label", data.publish_label)}
                    </Button>
                    <Button size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                  </div>
                </form>
              </div>
            </div>
          </div>
        </div>
      }
    />
  );
}
