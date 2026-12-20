import { loopEnd, loopStart, slot, type Mode } from "../slots.ts";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

// The administrator's list of schools (ADR 0065). One row per school, added here and offered to the signup
// form on its next render, so a new school never needs a rebuild. An account with no row is external, and
// that is a fact about its foreign key rather than a column this page writes.

export interface OrganisationRow {
  id: string;
  name: string;
}

export interface OrganisationsFixture {
  site_name: string;
  heading: string;
  lede: string;
  list_heading: string;
  empty_label: string;
  name_label: string;
  submit_label: string;
  action: string;
  csrf_token: string;
  organisations: OrganisationRow[];
}

export const orgsFixture: Record<Locale, OrganisationsFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "โรงเรียน",
    lede: "รายชื่อโรงเรียนที่ผู้ดูแลเพิ่มไว้ ผู้สมัครเลือกจากรายการนี้",
    list_heading: "รายชื่อที่ใช้อยู่",
    empty_label: "ยังไม่มีโรงเรียนในรายการ",
    name_label: "ชื่อโรงเรียน",
    submit_label: "เพิ่มโรงเรียน",
    action: "/admin/orgs",
    csrf_token: "csrf",
    organisations: [
      { id: "a0000001-1111-4111-8111-0000000000aa", name: "MWIT" },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "Schools",
    lede: "The schools an administrator added; the signup form offers them.",
    list_heading: "Schools in use",
    empty_label: "No school in the list yet",
    name_label: "School name",
    submit_label: "Add school",
    action: "/admin/orgs",
    csrf_token: "csrf",
    organisations: [
      { id: "a0000001-1111-4111-8111-0000000000aa", name: "MWIT" },
    ],
  },
};

export function AdminOrgs({ mode, data }: { mode: Mode; data: OrganisationsFixture }) {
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

          <div className="split-asymmetric">
            <FluidBox label={slot(mode, "submit_label", data.submit_label)}>
              <form className="grid gap-4" method="post" action={slot(mode, "action", data.action)}>
                <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                <label className="grid gap-1">
                  <span className="label-text">{slot(mode, "name_label", data.name_label)}</span>
                  <input
                    className="input input-bordered w-full"
                    type="text"
                    name="name"
                    maxLength={120}
                    required
                  />
                </label>
                <button className="tui-btn tui-btn-primary w-fit" type="submit">
                  {slot(mode, "submit_label", data.submit_label)}
                </button>
              </form>
            </FluidBox>

            <FluidBox label={slot(mode, "list_heading", data.list_heading)}>
              <table className="data-table">
                <tbody>
                  {mode === "template" ? (
                    <>
                      {loopStart(mode, "organisation", "organisations")}
                      <tr>
                        <td>{slot(mode, "organisation.name", "")}</td>
                        <td className="num opacity-65">{slot(mode, "organisation.id", "")}</td>
                      </tr>
                      {loopEnd(mode)}
                    </>
                  ) : null}
                  {mode === "design"
                    ? data.organisations.map((organisation) => (
                        <tr key={organisation.id}>
                          <td>{organisation.name}</td>
                          <td className="num opacity-65">{organisation.id}</td>
                        </tr>
                      ))
                    : null}
                </tbody>
              </table>
            </FluidBox>
          </div>
        </div>
      }
    />
  );
}
