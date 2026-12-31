import { useState } from "react";
import { endWhen, slot, when, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { OtpSlots } from "./auth_totp.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface AuthStepUpFixture {
  site_name: string;
  heading: string;
  badge: string;
  lede: string;
  target_label: string;
  target_path: string;
  window_label: string;
  window_value: string;
  code_label: string;
  submit_label: string;
  cancel_href: string;
  cancel_label: string;
  error_message: string;
  has_error: boolean;
  action: string;
  csrf_token: string;
  next: string;
}

export const authStepUpFixture: Record<Locale, AuthStepUpFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ยืนยันสิทธิ์ผู้ดูแลระบบ",
    badge: "elevated access",
    lede: "คำสั่งผู้ดูแลระบบต้องใช้รหัสยืนยันตัวตนล่าสุดสำหรับเซสชันนี้",
    target_label: "ปลายทาง",
    target_path: "/admin",
    window_label: "อายุสิทธิ์ชั่วคราว",
    window_value: "15 นาที",
    code_label: "รหัสยืนยันตัวตน",
    submit_label: "ยืนยันการยกระดับสิทธิ์",
    cancel_href: "/tasks",
    cancel_label: "ยกเลิกและกลับไปหน้าแบบฝึกหัด",
    error_message: "",
    has_error: false,
    action: "/auth/step-up",
    csrf_token: "0f8c1a5e7b9d4c2a",
    next: "/admin",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Confirm admin access",
    badge: "elevated access",
    lede: "Admin actions need a fresh authenticator code for this session.",
    target_label: "Target route",
    target_path: "/admin",
    window_label: "Elevation window",
    window_value: "15 min",
    code_label: "Authenticator code",
    submit_label: "Confirm step-up",
    cancel_href: "/tasks",
    cancel_label: "Cancel and return to tasks",
    error_message: "",
    has_error: false,
    action: "/auth/step-up",
    csrf_token: "0f8c1a5e7b9d4c2a",
    next: "/admin",
  },
};

export function AuthStepUp({ mode, data }: { mode: Mode; data: AuthStepUpFixture }) {
  const [code, setCode] = useState<string>("");
  const [previewMessage, setPreviewMessage] = useState<string>("");

  const handlePreviewSubmit = (event: React.FormEvent) => {
    event.preventDefault();
    if (code.length < 6) {
      setPreviewMessage(
        data.target_label === "Target route"
          ? "Enter all six digits to confirm elevated access."
          : "กรุณากรอกรหัสให้ครบ 6 หลัก",
      );
      return;
    }
    setPreviewMessage(
      data.target_label === "Target route"
        ? "Design preview only — live confirmation posts to /auth/step-up with CSRF protection."
        : "หน้าต่างออกแบบเท่านั้น — ระบบจริงจะส่งคำขอยืนยันพร้อม CSRF ไปยัง /auth/step-up",
    );
  };

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="auth-solo is-canon auth-stepup-wrap">
          <div box-="square" shear-="top" className="fluid-box is-warn">
            <div className="fluid-box-header">
              <span is-="badge" cap-="round" variant-="foreground0" className="edge-badge">
                {slot(mode, "badge", data.badge)}
              </span>
            </div>
            <div className="fluid-box-content cell-stack">
              <div className="auth-oidc-head">
                <h1>{slot(mode, "heading", data.heading)}</h1>
                <p className="m-0 text-muted">{slot(mode, "lede", data.lede)}</p>
              </div>

              <dl className="stepup-context digits">
                <div className="stepup-context-item">
                  <dt>{slot(mode, "target_label", data.target_label)}</dt>
                  <dd>{slot(mode, "target_path", data.target_path)}</dd>
                </div>
                <div className="stepup-context-item">
                  <dt>{slot(mode, "window_label", data.window_label)}</dt>
                  <dd>{slot(mode, "window_value", data.window_value)}</dd>
                </div>
              </dl>

              <div is-="separator" cap-="bisect" className="accent-separator is-warn" />

              <form
                className="cell-stack"
                method="post"
                action={slot(mode, "action", data.action)}
                onSubmit={mode === "design" ? handlePreviewSubmit : undefined}
              >
                <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                <input type="hidden" name="next" value={slot(mode, "next", data.next)} />

                {mode === "template" ? (
                  <label className="cell-input-row" htmlFor="code">
                    <span className="label-text">{slot(mode, "code_label", data.code_label)}</span>
                    <span className="prompt-line">
                      <span className="prompt-mark" aria-hidden="true">›</span>
                      <input
                        id="code"
                        name="code"
                        type="text"
                        inputMode="numeric"
                        autoComplete="one-time-code"
                        pattern="[0-9]*"
                        maxLength={6}
                        required
                      />
                    </span>
                  </label>
                ) : (
                  <OtpSlots
                    value={code}
                    inputId="code"
                    label={data.code_label}
                    hasError={data.has_error}
                    onChange={(next) => {
                      setCode(next);
                      setPreviewMessage("");
                    }}
                  />
                )}

                {mode === "template" ? (
                  <>
                    {when(mode, "has_error")}
                    <p className="auth-alert-line is-danger" role="alert">
                      {slot(mode, "error_message", data.error_message)}
                    </p>
                    {endWhen(mode)}
                  </>
                ) : (
                  (data.has_error || previewMessage !== "") && (
                    <p
                      className={data.has_error || code.length < 6 ? "auth-alert-line is-danger" : "auth-alert-line is-warn"}
                      role="alert"
                    >
                      {previewMessage !== "" ? previewMessage : data.error_message}
                    </p>
                  )
                )}

                <button type="submit" className="tui-btn tui-btn-primary w-full">
                  {slot(mode, "submit_label", data.submit_label)}
                </button>
              </form>
            </div>
          </div>

          <div className="auth-method-row">
            <Button variant="ghost" size="sm" href={slot(mode, "cancel_href", data.cancel_href)}>
              ← {slot(mode, "cancel_label", data.cancel_label)}
            </Button>
          </div>
        </div>
      }
    />
  );
}
