import { slot, type Mode } from "../slots.ts";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

// The public retention page. ADR 0064 decides the rule; the sentence itself is a public setting, so the
// page renders the site's own words rather than a copy kept beside this component.
export interface PolicyFixture {
  site_name: string;
  heading: string;
  lede: string;
  notice: string;
}

export const policyFixture: Record<Locale, PolicyFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ความเป็นส่วนตัวและการเก็บข้อมูล",
    lede: "ข้อมูลของผู้เรียนได้รับการดูแลอย่างไร",
    notice: "ข้อมูลของผู้เรียนจะถูกเก็บไว้ตราบเท่าที่บัญชียังอยู่ ลบเมื่อบัญชีถูกลบ และขอลบได้ทุกเมื่อ",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Privacy and retention",
    lede: "What happens to a learner's data",
    notice:
      "A learner's data is kept while the account exists, deleted with it, and a request to remove it may be made at any time.",
  },
};

export function Policy({ mode, data }: { mode: Mode; data: PolicyFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="page-shell">
          <div className="policy-grid">
            <div className="auth-aside">
              <h1>{slot(mode, "heading", data.heading)}</h1>
              <p>{slot(mode, "lede", data.lede)}</p>
            </div>
            <FluidBox label={slot(mode, "heading", data.heading)}>
              <p className="m-0 max-w-prose">{slot(mode, "notice", data.notice)}</p>
            </FluidBox>
          </div>
        </div>
      }
    />
  );
}
