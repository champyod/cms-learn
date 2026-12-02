import { loopEnd, loopStart, slot, type Mode } from "../slots.ts";
import { Layout } from "./layout.tsx";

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

export const orgsFixture: OrganisationsFixture = {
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
};

export function AdminOrgs({ mode, data }: { mode: Mode; data: OrganisationsFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <>
          <h1 className="text-2xl font-semibold tracking-tight">{slot(mode, "heading", data.heading)}</h1>
          <p className="mt-1 opacity-70">{slot(mode, "lede", data.lede)}</p>

          <form className="mt-6 flex max-w-sm gap-3" method="post" action={slot(mode, "action", data.action)}>
            <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
            <label className="form-control flex-1">
              <span className="label-text">{slot(mode, "name_label", data.name_label)}</span>
              <input
                className="input input-bordered w-full"
                type="text"
                name="name"
                maxLength={120}
                required
              />
            </label>
            <button className="btn btn-primary self-end" type="submit">
              {slot(mode, "submit_label", data.submit_label)}
            </button>
          </form>

          <h2 className="mt-8 text-lg font-semibold">{slot(mode, "list_heading", data.list_heading)}</h2>
          {mode === "template" ? (
            <>
              {loopStart(mode, "organisation", "organisations")}
              <div className="mt-2 flex items-baseline justify-between border-b border-base-300 py-1">
                <span>{slot(mode, "organisation.name", "")}</span>
                <span className="text-xs opacity-60">{slot(mode, "organisation.id", "")}</span>
              </div>
              {loopEnd(mode)}
            </>
          ) : null}
          {mode === "design"
            ? data.organisations.map((organisation) => (
                <div
                  key={organisation.id}
                  className="mt-2 flex items-baseline justify-between border-b border-base-300 py-1"
                >
                  <span>{organisation.name}</span>
                  <span className="text-xs opacity-60">{organisation.id}</span>
                </div>
              ))
            : null}
        </>
      }
    />
  );
}
