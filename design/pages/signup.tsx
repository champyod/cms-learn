import { endWhen, loopEnd, loopStart, slot, when, type Mode } from "../slots.ts";
import type { SignupFixture } from "../fixtures.ts";
import { Button } from "../components/Button.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";

// The sign-up page. Like the sign-in form it writes no value attribute, so a refused submission is shown a
// message and never the password that was typed.
export interface OrganisationOption {
  id: string;
  name: string;
}

// The retention sentence beside the submit control is the site's own setting, the same value the policy
// page renders; this component holds no copy of the words.
export interface RetentionNotice {
  notice: string;
  href: string;
  link_label: string;
}

export function Signup({
  mode,
  data,
  organisations,
  retention,
}: {
  mode: Mode;
  data: SignupFixture;
  organisations: OrganisationOption[];
  retention: RetentionNotice;
}) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.title}
      body={
        <div className="page-shell">
          <div className="auth-split">
            <div className="auth-aside">
              <h1>{slot(mode, "title", data.title)}</h1>
              <p>{slot(mode, "lede", data.lede)}</p>
              <p className="text-sm text-error">{slot(mode, "message", data.message)}</p>
              {when(mode, "has_retention_notice")}
              <p className="text-xs opacity-70">
                {slot(mode, "retention_notice", retention.notice)}{" "}
                <a className="link link-hover" href={slot(mode, "retention_href", retention.href)}>
                  {slot(mode, "retention_link_label", retention.link_label)}
                </a>
              </p>
              {endWhen(mode)}
            </div>
            <FluidBox label={slot(mode, "title", data.title)}>
              <form
                className="grid gap-5"
                method="post"
                action={slot(mode, "action", "/signup")}
                onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}
              >
                <PromptField
                  mode={mode}
                  name="email"
                  label={slot(mode, "email_label", data.email_label)}
                  type="email"
                  autoComplete="email"
                  isRequired
                  placeholder={slot(mode, "email_placeholder", data.email_label)}
                />
                <PromptField
                  mode={mode}
                  name="handle"
                  label={slot(mode, "handle_label", data.handle_label)}
                  autoComplete="username"
                  isRequired
                />
                <label className="block">
                  <span className="label-text">{slot(mode, "organisation_label", "โรงเรียน")}</span>
                  <span className="prompt-line mt-1">
                    <span className="prompt-mark" aria-hidden="true">
                      &rsaquo;
                    </span>
                    <select name="organisation_id" className="w-full bg-transparent outline-none">
                      <option value="">{slot(mode, "no_organisation_label", "ไม่ใช่โรงเรียนในรายการ")}</option>
                      {mode === "template" ? (
                        <>
                          {loopStart(mode, "organisation", "organisations")}
                          <option value={slot(mode, "organisation.id", "")}>
                            {slot(mode, "organisation.name", "")}
                          </option>
                          {loopEnd(mode)}
                        </>
                      ) : (
                        organisations.map((organisation) => (
                          <option key={organisation.id} value={organisation.id}>
                            {organisation.name}
                          </option>
                        ))
                      )}
                    </select>
                  </span>
                </label>
                <PromptField
                  mode={mode}
                  name="password"
                  label={slot(mode, "password_label", data.password_label)}
                  type="password"
                  autoComplete="new-password"
                  isRequired
                />
                <div className="flex flex-wrap items-center justify-between gap-4 pt-2">
                  <Button size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                  <a className="link link-hover text-sm" href={slot(mode, "signin_href", "/signin")}>
                    {slot(mode, "signin_label", data.signin_label)}
                  </a>
                </div>
              </form>
            </FluidBox>
          </div>
        </div>
      }
    />
  );
}
