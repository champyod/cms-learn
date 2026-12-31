import { useState } from "react";
import { endWhen, slot, when, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface AuthPasskeyFixture {
  site_name: string;
  heading: string;
  badge: string;
  lede: string;
  device_note: string;
  email_toggle_label: string;
  email_label: string;
  email_placeholder: string;
  email_help: string;
  submit_label: string;
  error_message: string;
  has_error: boolean;
  password_href: string;
  password_label: string;
  oidc_href: string;
  oidc_label: string;
  options_url: string;
  finish_url: string;
  next: string;
}

export const authPasskeyFixture: Record<Locale, AuthPasskeyFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "เข้าสู่ระบบด้วย Passkey",
    badge: "webauthn",
    lede: "ยืนยันตัวตนด้วยลายนิ้วมือ ใบหน้า หรือรหัสล็อกหน้าจอของอุปกรณ์นี้โดยไม่ต้องพิมพ์รหัสผ่าน",
    device_note: "กุญแจส่วนตัวจะถูกเก็บไว้ในอุปกรณ์ของคุณเท่านั้น และจะไม่ถูกส่งมายังเซิร์ฟเวอร์",
    email_toggle_label: "ระบุอีเมล (หลาย Passkey)",
    email_label: "อีเมล",
    email_placeholder: "you@school.ac.th",
    email_help: "จำเป็นเฉพาะเมื่อบัญชีของคุณลงทะเบียน Passkey ไว้มากกว่าหนึ่งรายการ",
    submit_label: "ใช้ Passkey",
    error_message: "",
    has_error: false,
    password_href: "/auth/sign-in",
    password_label: "ใช้รหัสผ่านแทน",
    oidc_href: "/auth/oidc",
    oidc_label: "เข้าสู่ระบบผ่านโรงเรียน (SSO)",
    options_url: "/auth/passkey/options",
    finish_url: "/auth/passkey",
    next: "/tasks",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Sign in with a passkey",
    badge: "webauthn",
    lede: "Verify using your device screen lock, fingerprint, or hardware key without typing a password.",
    device_note: "Your private key stays inside this device and never leaves it.",
    email_toggle_label: "Use email (multiple passkeys)",
    email_label: "Email",
    email_placeholder: "you@school.ac.th",
    email_help: "Required only when your account has more than one passkey.",
    submit_label: "Use passkey",
    error_message: "",
    has_error: false,
    password_href: "/auth/sign-in",
    password_label: "Use a password instead",
    oidc_href: "/auth/oidc",
    oidc_label: "School single sign-on",
    options_url: "/auth/passkey/options",
    finish_url: "/auth/passkey",
    next: "/tasks",
  },
};

function KeyGlyph() {
  return (
    <svg
      className="auth-key-glyph"
      width="40"
      height="40"
      viewBox="0 0 24 24"
      fill="none"
      stroke="currentColor"
      strokeWidth="1.5"
      strokeLinecap="square"
      aria-hidden="true"
    >
      <circle cx="8" cy="12" r="4" />
      <path d="M12 12h9" />
      <path d="M18 12v3" />
      <path d="M21 12v2" />
    </svg>
  );
}

export function AuthPasskey({ mode, data }: { mode: Mode; data: AuthPasskeyFixture }) {
  const [statusNote, setStatusNote] = useState<string>("");

  const handlePreviewTrigger = () => {
    setStatusNote(
      data.password_label === "Use a password instead"
        ? "WebAuthn prompt is not connected in design preview. On the live gateway, this posts to /auth/passkey/options."
        : "หน้าต่างออกแบบยังไม่ได้เชื่อมต่อ WebAuthn เมื่อรันระบบจริงจะเรียก /auth/passkey/options",
    );
  };

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="auth-solo is-canon auth-passkey-wrap">
          <div box-="round" shear-="top" className="fluid-box auth-passkey-card">
            <div className="fluid-box-header">
              <span is-="badge" cap-="round" variant-="foreground0" className="edge-badge">
                {slot(mode, "badge", data.badge)}
              </span>
            </div>
            <div className="fluid-box-content cell-stack">
              <div className="auth-passkey-hero">
                <div className="auth-passkey-icon-frame">
                  <KeyGlyph />
                </div>
                <div className="auth-passkey-copy">
                  <h1>{slot(mode, "heading", data.heading)}</h1>
                  <p className="m-0 text-muted">{slot(mode, "lede", data.lede)}</p>
                </div>
              </div>

              <div is-="separator" cap-="bisect" className="accent-separator" />

              {mode === "template" ? (
                <>
                  {when(mode, "has_error")}
                  <p className="auth-alert-line is-danger" role="alert">
                    {slot(mode, "error_message", data.error_message)}
                  </p>
                  {endWhen(mode)}
                </>
              ) : (
                (data.has_error || statusNote !== "") && (
                  <p className="auth-alert-line is-warn" role="alert" id="passkey-error">
                    {statusNote !== "" ? statusNote : data.error_message}
                  </p>
                )
              )}

              {mode === "template" && (
                <p id="passkey-error" className="m-0 text-sm text-error" role="alert" />
              )}

              <details is-="accordion" className="cell-accordion auth-optional-email">
                <summary>{slot(mode, "email_toggle_label", data.email_toggle_label)}</summary>
                <div className="auth-optional-body">
                  <PromptField
                    mode={mode}
                    name="email"
                    label={slot(mode, "email_label", data.email_label)}
                    type="email"
                    autoComplete="username webauthn"
                    placeholder={slot(mode, "email_placeholder", data.email_placeholder)}
                  />
                  <p className="m-0 text-muted">{slot(mode, "email_help", data.email_help)}</p>
                </div>
              </details>

              <button
                type="button"
                className="tui-btn tui-btn-primary w-full"
                data-passkey="true"
                data-options-url={slot(mode, "options_url", data.options_url)}
                data-finish-url={slot(mode, "finish_url", data.finish_url)}
                data-next={slot(mode, "next", data.next)}
                onClick={mode === "design" ? handlePreviewTrigger : undefined}
              >
                {slot(mode, "submit_label", data.submit_label)}
              </button>

              <p className="auth-device-note m-0">{slot(mode, "device_note", data.device_note)}</p>
            </div>
          </div>

          <div className="auth-method-row">
            <Button variant="outline" size="sm" href={slot(mode, "password_href", data.password_href)}>
              {slot(mode, "password_label", data.password_label)}
            </Button>
            <Button variant="ghost" size="sm" href={slot(mode, "oidc_href", data.oidc_href)}>
              {slot(mode, "oidc_label", data.oidc_label)}
            </Button>
          </div>
        </div>
      }
    />
  );
}
