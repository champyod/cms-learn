import { endWhen, otherwise, slot, when, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface VerifyFixture {
  site_name: string;
  heading: string;
  state_label: string;
  message: string;
  is_ok: boolean;
  is_pending: boolean;
  is_error: boolean;
  primary_href: string;
  primary_label: string;
  secondary_href: string;
  secondary_label: string;
}

export const verifyFixture: Record<Locale, VerifyFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "การยืนยันอีเมล",
    state_label: "ยืนยันแล้ว",
    message: "อีเมลของคุณได้รับการยืนยันแล้ว สามารถเข้าสู่ระบบได้ทันที",
    is_ok: true,
    is_pending: false,
    is_error: false,
    primary_href: "/signin?verified=active",
    primary_label: "ไปหน้าเข้าสู่ระบบ",
    secondary_href: "/signup",
    secondary_label: "กลับไปหน้าสมัครสมาชิก",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Email verification",
    state_label: "verified",
    message: "Your email address is verified. You can sign in now.",
    is_ok: true,
    is_pending: false,
    is_error: false,
    primary_href: "/signin?verified=active",
    primary_label: "Continue to sign in",
    secondary_href: "/signup",
    secondary_label: "Back to sign up",
  },
};

export function Verify({ mode, data }: { mode: Mode; data: VerifyFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="auth-solo is-canon">
          <div className="auth-solo-head">
            <h1>{slot(mode, "heading", data.heading)}</h1>
          </div>

          <div
            box-="round"
            shear-="top"
            className={
              mode === "template"
                ? "fluid-box {% if is_ok %}is-ok{% else %}{% if is_pending %}is-warn{% else %}is-danger{% endif %}{% endif %}"
                : data.is_ok
                  ? "fluid-box is-ok"
                  : data.is_pending
                    ? "fluid-box is-warn"
                    : "fluid-box is-danger"
            }
          >
            <div className="fluid-box-header">
              <span is-="badge" cap-="round" variant-="foreground0" className="edge-badge">
                {slot(mode, "state_label", data.state_label)}
              </span>
            </div>
            <div className="fluid-box-content cell-stack">
              <p className="m-0">{slot(mode, "message", data.message)}</p>
              <div
                is-="separator"
                cap-="bisect"
                className={
                  mode === "template"
                    ? "accent-separator {% if is_ok %}is-ok{% else %}{% if is_pending %}is-warn{% else %}is-danger{% endif %}{% endif %}"
                    : data.is_ok
                      ? "accent-separator is-ok"
                      : data.is_pending
                        ? "accent-separator is-warn"
                        : "accent-separator is-danger"
                }
              />
              <div className="cell-actions-row">
                {mode === "template" ? (
                  <>
                    {when(mode, "is_error")}
                    <Button variant="outline" size="sm" href={slot(mode, "secondary_href", data.secondary_href)}>
                      {slot(mode, "secondary_label", data.secondary_label)}
                    </Button>
                    {otherwise(mode)}
                    <Button size="sm" href={slot(mode, "primary_href", data.primary_href)}>
                      {slot(mode, "primary_label", data.primary_label)}
                    </Button>
                    {endWhen(mode)}
                  </>
                ) : data.is_error ? (
                  <Button variant="outline" size="sm" href={data.secondary_href}>
                    {data.secondary_label}
                  </Button>
                ) : (
                  <Button size="sm" href={data.primary_href}>
                    {data.primary_label}
                  </Button>
                )}
              </div>
            </div>
          </div>
        </div>
      }
    />
  );
}
