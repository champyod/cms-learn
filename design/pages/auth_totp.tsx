import { useState } from "react";
import { endWhen, slot, when, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface AuthTotpFixture {
  site_name: string;
  heading: string;
  badge: string;
  lede: string;
  code_label: string;
  window_note: string;
  submit_label: string;
  back_href: string;
  back_label: string;
  error_message: string;
  has_error: boolean;
  action: string;
  next: string;
}

export const authTotpFixture: Record<Locale, AuthTotpFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ยืนยันรหัสสองชั้น",
    badge: "totp",
    lede: "กรอกรหัส 6 หลักล่าสุดจากแอปยืนยันตัวตนของคุณ",
    code_label: "รหัส 6 หลักจากแอปยืนยันตัวตน",
    window_note: "รหัสจะเปลี่ยนทุก 30 วินาที",
    submit_label: "ยืนยันรหัส",
    back_href: "/auth/sign-in",
    back_label: "กลับไปหน้าเข้าสู่ระบบ",
    error_message: "",
    has_error: false,
    action: "/auth/totp",
    next: "/tasks",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Two-factor verification",
    badge: "totp",
    lede: "Enter the current six-digit code from your authenticator app.",
    code_label: "Six-digit authenticator code",
    window_note: "Codes rotate every 30 seconds.",
    submit_label: "Verify code",
    back_href: "/auth/sign-in",
    back_label: "Back to sign in",
    error_message: "",
    has_error: false,
    action: "/auth/totp",
    next: "/tasks",
  },
};

export function OtpSlots({
  value,
  inputId,
  label,
  hasError,
  onChange,
}: {
  value: string;
  inputId: string;
  label: string;
  hasError: boolean;
  onChange: (next: string) => void;
}) {
  const digits = value.replace(/\D/g, "").slice(0, 6);
  const chars = Array.from({ length: 6 }, (_, index) => digits[index] ?? "");
  return (
    <div className="otp-field">
      <label className="otp-label" htmlFor={inputId}>
        {label}
      </label>
      <div className={hasError ? "otp-input-wrap is-danger" : "otp-input-wrap"}>
        <input
          id={inputId}
          name="code"
          type="text"
          className="otp-native-input"
          inputMode="numeric"
          autoComplete="one-time-code"
          pattern="[0-9]{6}"
          maxLength={6}
          required
          value={digits}
          onChange={(event) => onChange(event.target.value.replace(/\D/g, "").slice(0, 6))}
          aria-invalid={hasError ? "true" : undefined}
        />
        <div className="otp-cells" aria-hidden="true">
          {chars.slice(0, 3).map((ch, idx) => (
            <span
              key={idx}
              className={
                idx === digits.length ? "otp-cell is-active" : ch !== "" ? "otp-cell is-filled" : "otp-cell"
              }
            >
              {ch !== "" ? ch : "·"}
            </span>
          ))}
          <span className="otp-gap">—</span>
          {chars.slice(3, 6).map((ch, idx) => {
            const pos = idx + 3;
            return (
              <span
                key={pos}
                className={
                  pos === digits.length ? "otp-cell is-active" : ch !== "" ? "otp-cell is-filled" : "otp-cell"
                }
              >
                {ch !== "" ? ch : "·"}
              </span>
            );
          })}
        </div>
      </div>
    </div>
  );
}

export function AuthTotp({ mode, data }: { mode: Mode; data: AuthTotpFixture }) {
  const [code, setCode] = useState<string>("");
  const [previewMessage, setPreviewMessage] = useState<string>("");

  const handlePreviewSubmit = (event: React.FormEvent) => {
    event.preventDefault();
    if (code.length < 6) {
      setPreviewMessage(
        data.back_label === "Back to sign in"
          ? "Enter all six digits before continuing."
          : "กรุณากรอกตัวเลขให้ครบทั้ง 6 หลัก",
      );
      return;
    }
    setPreviewMessage(
      data.back_label === "Back to sign in"
        ? "Design preview only — live verification posts to /auth/totp."
        : "หน้าต่างออกแบบเท่านั้น — ระบบจริงจะส่งไปยัง /auth/totp",
    );
  };

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="auth-solo is-canon auth-totp-wrap">
          <div className="auth-totp-head">
            <h1>{slot(mode, "heading", data.heading)}</h1>
            <p className="m-0 text-muted">{slot(mode, "lede", data.lede)}</p>
          </div>

          <div box-="square" shear-="top" className="fluid-box">
            <div className="fluid-box-header">
              <span is-="badge" variant-="foreground0" className="edge-badge">
                {slot(mode, "badge", data.badge)}
              </span>
            </div>
            <div className="fluid-box-content">
              <form
                className="cell-stack"
                method="post"
                action={slot(mode, "action", data.action)}
                onSubmit={mode === "design" ? handlePreviewSubmit : undefined}
              >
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

                <p className="otp-window-note m-0">
                  <span aria-hidden="true">◷</span> {slot(mode, "window_note", data.window_note)}
                </p>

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
            <Button variant="ghost" size="sm" href={slot(mode, "back_href", data.back_href)}>
              ← {slot(mode, "back_label", data.back_label)}
            </Button>
          </div>
        </div>
      }
    />
  );
}
