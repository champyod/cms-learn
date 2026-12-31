import { slot, type Mode } from "../slots.ts";
import { Button } from "../components/Button.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface ErrorPageFixture {
  site_name: string;
  status_code: number;
  heading: string;
  message: string;
  request_id_label: string;
  request_id: string;
  primary_href: string;
  primary_label: string;
  secondary_href: string;
  secondary_label: string;
  is_server_error: boolean;
}

export const errorPageFixture: Record<Locale, ErrorPageFixture> = {
  th: {
    site_name: "CMS Learn",
    status_code: 404,
    heading: "ไม่พบหน้าที่ต้องการ",
    message: "ไม่มีหน้าเว็บหรือรายการโจทย์ตามที่อยู่นี้ ตรวจสอบลิงก์อีกครั้งหรือกลับไปหน้าแบบฝึกหัด",
    request_id_label: "รหัสคำขอ",
    request_id: "req-7c90e4a21b",
    primary_href: "/tasks",
    primary_label: "กลับไปหน้าแบบฝึกหัด",
    secondary_href: "/auth/sign-in",
    secondary_label: "ไปหน้าเข้าสู่ระบบ",
    is_server_error: false,
  },
  en: {
    site_name: "CMS Learn",
    status_code: 404,
    heading: "Page not found",
    message: "No page or task exists at this address. Check the URL or return to the task bank.",
    request_id_label: "Request id",
    request_id: "req-7c90e4a21b",
    primary_href: "/tasks",
    primary_label: "Return to task bank",
    secondary_href: "/auth/sign-in",
    secondary_label: "Sign in",
    is_server_error: false,
  },
};

export function ErrorPage({ mode, data }: { mode: Mode; data: ErrorPageFixture }) {
  const toneClass = data.is_server_error || data.status_code >= 500 || data.status_code === 403
    ? "is-danger"
    : "is-warn";

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="auth-solo is-canon error-page-wrap">
          <div box-="square" shear-="top" className={"fluid-box " + toneClass}>
            <div className="fluid-box-header">
              <span is-="badge" cap-="round" variant-="foreground0" className="edge-badge digits">
                HTTP {slot(mode, "status_code", String(data.status_code))}
              </span>
            </div>
            <div className="fluid-box-content error-card-body">
              <div className="error-code-block digits" aria-hidden="true">
                {slot(mode, "status_code", String(data.status_code))}
              </div>
              <div className="error-copy">
                <h1>{slot(mode, "heading", data.heading)}</h1>
                <p className="m-0 text-muted">{slot(mode, "message", data.message)}</p>
                <p className="error-req-id digits m-0">
                  {slot(mode, "request_id_label", data.request_id_label)}:{" "}
                  <span>{slot(mode, "request_id", data.request_id)}</span>
                </p>
              </div>
            </div>
            <div className="error-card-footer">
              <Button variant="primary" size="sm" href={slot(mode, "primary_href", data.primary_href)}>
                {slot(mode, "primary_label", data.primary_label)}
              </Button>
              <Button variant="ghost" size="sm" href={slot(mode, "secondary_href", data.secondary_href)}>
                {slot(mode, "secondary_label", data.secondary_label)}
              </Button>
            </div>
          </div>
        </div>
      }
    />
  );
}
