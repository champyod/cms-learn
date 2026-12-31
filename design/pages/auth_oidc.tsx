import { endWhen, slot, when, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface AuthOidcFixture {
  site_name: string;
  heading: string;
  badge: string;
  lede: string;
  flow_browser: string;
  flow_idp: string;
  flow_cms: string;
  rule_verified: string;
  rule_no_password: string;
  submit_label: string;
  sso_href: string;
  password_href: string;
  password_label: string;
  error_message: string;
  has_error: boolean;
}

export const authOidcFixture: Record<Locale, AuthOidcFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "เข้าสู่ระบบผ่านโรงเรียน",
    badge: "oidc sso",
    lede: "ใช้บัญชีผู้ให้บริการยืนยันตัวตนของโรงเรียนเพื่อเข้าสู่ระบบและเชื่อมโยงบัญชีอัตโนมัติ",
    flow_browser: "เบราว์เซอร์",
    flow_idp: "ระบบโรงเรียน",
    flow_cms: "CMS Learn",
    rule_verified: "เฉพาะบัญชีโรงเรียนที่ยืนยันอีเมลแล้วเท่านั้นที่จะเชื่อมโยงอัตโนมัติ",
    rule_no_password: "รหัสผ่านโรงเรียนของคุณจะถูกกรอกที่ระบบโรงเรียนเท่านั้น",
    submit_label: "ดำเนินการต่อด้วย SSO โรงเรียน",
    sso_href: "/auth/oidc/start?provider=school",
    password_href: "/auth/sign-in",
    password_label: "ใช้รหัสผ่านแทน",
    error_message: "",
    has_error: false,
  },
  en: {
    site_name: "CMS Learn",
    heading: "School single sign-on",
    badge: "oidc sso",
    lede: "Sign in with your school identity provider. Only verified school accounts link automatically.",
    flow_browser: "Browser",
    flow_idp: "School IdP",
    flow_cms: "CMS Learn",
    rule_verified: "Only verified school email claims link automatically.",
    rule_no_password: "Your school password is entered only on your school's sign-in page.",
    submit_label: "Continue with school SSO",
    sso_href: "/auth/oidc/start?provider=school",
    password_href: "/auth/sign-in",
    password_label: "Use a password instead",
    error_message: "",
    has_error: false,
  },
};

export function AuthOidc({ mode, data }: { mode: Mode; data: AuthOidcFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="auth-solo is-canon auth-oidc-wrap">
          <div box-="round" shear-="top" className="fluid-box">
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

              <div className="oidc-handoff-strip" aria-hidden="true">
                <span className="oidc-node">{slot(mode, "flow_browser", data.flow_browser)}</span>
                <span className="oidc-arrow">──►</span>
                <span className="oidc-node is-accent">{slot(mode, "flow_idp", data.flow_idp)}</span>
                <span className="oidc-arrow">──►</span>
                <span className="oidc-node">{slot(mode, "flow_cms", data.flow_cms)}</span>
              </div>

              {mode === "template" ? (
                <>
                  {when(mode, "has_error")}
                  <p className="auth-alert-line is-danger" role="alert">
                    {slot(mode, "error_message", data.error_message)}
                  </p>
                  {endWhen(mode)}
                </>
              ) : (
                data.has_error && (
                  <p className="auth-alert-line is-danger" role="alert">
                    {data.error_message}
                  </p>
                )
              )}

              <ul className="oidc-rule-list" marker-="round-tree">
                <li>{slot(mode, "rule_verified", data.rule_verified)}</li>
                <li>{slot(mode, "rule_no_password", data.rule_no_password)}</li>
              </ul>

              <Button
                className="w-full"
                href={slot(mode, "sso_href", data.sso_href)}
              >
                {slot(mode, "submit_label", data.submit_label)} →
              </Button>
            </div>
          </div>

          <div className="auth-method-row">
            <Button variant="ghost" size="sm" href={slot(mode, "password_href", data.password_href)}>
              ← {slot(mode, "password_label", data.password_label)}
            </Button>
          </div>
        </div>
      }
    />
  );
}
