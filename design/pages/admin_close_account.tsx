import { endWhen, slot, when, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface CloseAccountFixture {
  site_name: string;
  heading: string;
  lede: string;
  consequence_heading: string;
  consequence_body: string;
  capability_label: string;
  capability_value: string;
  learner_id_label: string;
  submit_label: string;
  back_href: string;
  back_label: string;
  notice: string;
  has_notice: boolean;
  message: string;
  has_message: boolean;
  action: string;
  csrf_token: string;
}

export const closeAccountFixture: Record<Locale, CloseAccountFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ปิดบัญชีผู้เรียน",
    lede: "คำสั่งนี้ไม่สามารถย้อนกลับได้ กรุณาตรวจสอบรหัสผู้เรียนก่อนกดยืนยัน",
    consequence_heading: "ผลที่ตามมา",
    consequence_body:
      "ชื่อผู้ใช้จะถูกเปลี่ยนเป็นรหัสปิดบัญชี อีเมล เวลาที่ยืนยัน รหัสผ่าน และระดับจะถูกลบ ส่วนรายการส่งคำตอบจะยังอยู่ติดกับบัญชี",
    capability_label: "สิทธิ์ที่ต้องมี",
    capability_value: "user:write",
    learner_id_label: "รหัสผู้เรียน",
    submit_label: "ปิดบัญชีถาวร",
    back_href: "/admin",
    back_label: "กลับไปหน้าแผงผู้ดูแล",
    notice: "",
    has_notice: false,
    message: "",
    has_message: false,
    action: "/admin/close-account",
    csrf_token: "0f8c1a5e7b9d4c2a",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Close a learner account",
    lede: "This action cannot be undone. Verify the learner id before confirming.",
    consequence_heading: "Consequence",
    consequence_body:
      "The handle becomes a closed tombstone and the email, verification time, password hash, and level are cleared. Submissions stay attached to the account.",
    capability_label: "Required capability",
    capability_value: "user:write",
    learner_id_label: "Learner id",
    submit_label: "Close account",
    back_href: "/admin",
    back_label: "Back to panel",
    notice: "",
    has_notice: false,
    message: "",
    has_message: false,
    action: "/admin/close-account",
    csrf_token: "0f8c1a5e7b9d4c2a",
  },
};

export function AdminCloseAccount({ mode, data }: { mode: Mode; data: CloseAccountFixture }) {
  const noSubmit = mode === "template" ? undefined : (event: React.FormEvent) => event.preventDefault();
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="auth-solo is-canon">
          <div className="auth-solo-head">
            <h1>{slot(mode, "heading", data.heading)}</h1>
            <p>{slot(mode, "lede", data.lede)}</p>
          </div>

          {mode === "template" ? (
            <>
              {when(mode, "has_notice")}
              <p className="cell-notice-slot text-success text-center">{slot(mode, "notice", data.notice)}</p>
              {endWhen(mode)}
              {when(mode, "has_message")}
              <p className="cell-notice-slot text-error text-center">{slot(mode, "message", data.message)}</p>
              {endWhen(mode)}
            </>
          ) : (
            <>
              {data.has_notice ? <p className="cell-notice-slot text-success text-center">{data.notice}</p> : null}
              {data.has_message ? <p className="cell-notice-slot text-error text-center">{data.message}</p> : null}
            </>
          )}

          <FluidBox label={slot(mode, "consequence_heading", data.consequence_heading)} className="is-danger" staticBorder>
            <div className="cell-stack">
              <div className="cell-rule-fact">
                <span className="opacity-70">{slot(mode, "capability_label", data.capability_label)}</span>
                <span is-="badge" cap-="ribbon" variant-="background2">
                  {slot(mode, "capability_value", data.capability_value)}
                </span>
              </div>
              <ul marker-="tree" className="m-0">
                <li>{slot(mode, "consequence_body", data.consequence_body)}</li>
              </ul>
              <div is-="separator" cap-="bisect" className="accent-separator is-danger" />
              <form
                className="cell-stack"
                method="post"
                action={slot(mode, "action", data.action)}
                onSubmit={noSubmit}
              >
                <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                <PromptField
                  mode={mode}
                  name="learner_id"
                  label={slot(mode, "learner_id_label", data.learner_id_label)}
                  isRequired
                  className="cell-input-row"
                />
                <div className="cell-bar-footer">
                  <Button variant="outline" size="sm" href={slot(mode, "back_href", data.back_href)}>
                    {slot(mode, "back_label", data.back_label)}
                  </Button>
                  <Button variant="danger" size="sm">
                    {slot(mode, "submit_label", data.submit_label)}
                  </Button>
                </div>
              </form>
            </div>
          </FluidBox>
        </div>
      }
    />
  );
}
