import { endWhen, loopEnd, loopStart, otherwise, slot, when, type Mode } from "../slots.ts";
import type { AdminFixture, AdminFixtureRow, LearnerRow, RoleFixture } from "../fixtures.ts";
import { RepeatList } from "../repeat.tsx";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";

// The administrator panel. One page, a roster and five forms, each worth one sentence: the server owns the
// authority, the token comparison and the audit row, so the page only carries the fields those actions read.
//
// Every form carries the session's token, because a missing token must be a refusal rather than a sign that
// nobody is signed in.

const placeholderRole: RoleFixture = { id: "", name: "" };

const placeholderAdministrator: AdminFixtureRow = { id: "", handle: "" };

const placeholderLearner: LearnerRow = {
  id: "",
  handle: "",
  status: "",
  level: "",
};

export function AdminHome({ mode, data }: { mode: Mode; data: AdminFixture }) {
  const noticeShown = mode === "template" || data.notice !== "";
  const messageShown = mode === "template" || data.message !== "";
  const learnersShown = mode === "template" || data.learners.length > 0;
  const noSubmit = mode === "template" ? undefined : (event: React.FormEvent) => event.preventDefault();
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.title}
      body={
        <div className="page-shell">
          <div className="page-head">
            <h1>{slot(mode, "title", data.title)}</h1>
            <p>
              {slot(mode, "lede", data.lede)} <strong>{slot(mode, "admin_handle", data.admin_handle)}</strong>
            </p>
          </div>
          <nav className="cell-panel-bar" aria-label="Panel sections">
            <div className="cell-panel-bar-links">
              <a href="/admin/generate">{slot(mode, "generate_link_label", data.generate_link_label)}</a>
              <a href="/admin/approve-task">{slot(mode, "approve_task_label", data.approve_task_label)}</a>
              <a href="/admin/publish">{slot(mode, "publish_task_label", data.publish_task_label)}</a>
              <a href="/admin/comparisons">{slot(mode, "comparisons_link_label", data.comparisons_link_label)}</a>
              <a href="/admin/models">{slot(mode, "models_link_label", data.models_link_label)}</a>
              <a href="/admin/orgs">{slot(mode, "orgs_link_label", data.orgs_link_label)}</a>
            </div>
            <a className="is-danger-link" href="/admin/close-account">
              {slot(mode, "close_account_label", data.close_account_label)}
            </a>
          </nav>
          {mode === "template" ? (
            <>
              {when(mode, "has_notice")}
              <p className="mb-4 text-success">{slot(mode, "notice", data.notice)}</p>
              {endWhen(mode)}
              {when(mode, "has_message")}
              <p className="mb-4 text-error">{slot(mode, "message", data.message)}</p>
              {endWhen(mode)}
            </>
          ) : (
            <>
              {data.notice !== "" && <p className="mb-4 text-success">{data.notice}</p>}
              {data.message !== "" && <p className="mb-4 text-error">{data.message}</p>}
            </>
          )}

          <FluidBox label={slot(mode, "roster_label", data.roster_label)}>
            {mode === "template" ? (
              <>
                {when(mode, "has_learners")}
                <table className="data-table">
                  <thead>
                    <tr>
                      <th>{slot(mode, "id_label", data.id_label)}</th>
                      <th>{slot(mode, "handle_label", data.handle_label)}</th>
                      <th>{slot(mode, "status_label", data.status_label)}</th>
                      <th>{slot(mode, "level_label", data.level_label)}</th>
                    </tr>
                  </thead>
                  <RepeatList
                    mode={mode}
                    tag="tbody"
                    alias="learner"
                    collection="learners"
                    items={data.learners}
                    placeholder={placeholderLearner}
                  >
                    {(learner) => (
                      <tr>
                        <td className="font-mono">{slot(mode, "learner.id", learner.id)}</td>
                        <td>{slot(mode, "learner.handle", learner.handle)}</td>
                        <td>{slot(mode, "learner.status", learner.status)}</td>
                        <td>{slot(mode, "learner.level", learner.level)}</td>
                      </tr>
                    )}
                  </RepeatList>
                </table>
                {otherwise(mode)}
                <p className="m-0 opacity-70">{slot(mode, "empty_label", data.empty_label)}</p>
                {endWhen(mode)}
              </>
            ) : learnersShown ? (
              <table className="data-table">
                <thead>
                  <tr>
                    <th>{slot(mode, "id_label", data.id_label)}</th>
                    <th>{slot(mode, "handle_label", data.handle_label)}</th>
                    <th>{slot(mode, "status_label", data.status_label)}</th>
                    <th>{slot(mode, "level_label", data.level_label)}</th>
                  </tr>
                </thead>
                <tbody>
                  {data.learners.map((learner) => (
                    <tr key={learner.id}>
                      <td className="font-mono">{learner.id}</td>
                      <td>{learner.handle}</td>
                      <td>{learner.status}</td>
                      <td>{learner.level}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            ) : (
              <p className="m-0 opacity-70">{data.empty_label}</p>
            )}
          </FluidBox>

          <section className="mt-8 cell-stack">
            <div className="split-2">
              <FluidBox label={slot(mode, "create_learner_label", data.create_learner_label)} staticBorder>
                <form className="cell-stack" action="/admin/create-learner" method="post" onSubmit={noSubmit}>
                  <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                  <Field mode={mode} label={slot(mode, "handle_label", data.handle_label)} name="handle" kind="text" required />
                  <Field mode={mode} label={slot(mode, "email_label", data.email_label)} name="email" kind="email" />
                  <Field mode={mode} label={slot(mode, "level_label", data.level_label)} name="level_id" kind="text" />
                  <Field mode={mode} label={slot(mode, "password_label", data.password_label)} name="password" kind="password" />
                  <Button className="w-fit" size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                </form>
              </FluidBox>

              <FluidBox label={slot(mode, "create_admin_label", data.create_admin_label)} staticBorder>
                <form className="cell-stack" action="/admin/create-admin" method="post" onSubmit={noSubmit}>
                  <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                  <Field mode={mode} label={slot(mode, "handle_label", data.handle_label)} name="handle" kind="text" required />
                  <Field mode={mode} label={slot(mode, "role_label", data.role_label)} name="roles" kind="text" />
                  <Field mode={mode} label={slot(mode, "password_label", data.password_label)} name="password" kind="password" />
                  <Button className="w-fit" size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                </form>
              </FluidBox>
            </div>

            <div className="cell-split-3">
              <FluidBox label={slot(mode, "approve_label", data.approve_label)} staticBorder>
                <form className="cell-stack" action="/admin/approve" method="post" onSubmit={noSubmit}>
                  <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                  <Field mode={mode} label={slot(mode, "learner_id_label", data.learner_id_label)} name="learner_id" kind="text" required />
                  <Button className="w-fit" size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                </form>
              </FluidBox>

              <FluidBox label={slot(mode, "issue_verification_label", data.issue_verification_label)} staticBorder>
                <form className="cell-stack" action="/admin/issue-verification" method="post" onSubmit={noSubmit}>
                  <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                  <Field mode={mode} label={slot(mode, "learner_id_label", data.learner_id_label)} name="learner_id" kind="text" required />
                  <Button className="w-fit" size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                </form>
              </FluidBox>

              <FluidBox label={slot(mode, "revoke_admin_label", data.revoke_admin_label)} staticBorder>
                <form className="cell-stack" action="/admin/revoke-admin" method="post" onSubmit={noSubmit}>
                  <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                  <Field mode={mode} label={slot(mode, "admin_id_label", data.admin_id_label)} name="admin_id" kind="text" required />
                  <Button className="w-fit" size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                </form>
              </FluidBox>
            </div>

            <FluidBox label={slot(mode, "grant_role_label", data.grant_role_label)} staticBorder>
              <div className="cell-panel-chips">
                <RepeatList
                  mode={mode}
                  tag="ul"
                  className="cell-panel-chips-row"
                  alias="role"
                  collection="roles"
                  items={data.roles}
                  placeholder={placeholderRole}
                >
                  {(role) => (
                    <li className="tag-chip">
                      {slot(mode, "role.name", role.name)} · {slot(mode, "role.id", role.id)}
                    </li>
                  )}
                </RepeatList>
                <RepeatList
                  mode={mode}
                  tag="ul"
                  className="cell-panel-chips-row"
                  alias="administrator"
                  collection="administrators"
                  items={data.administrators}
                  placeholder={placeholderAdministrator}
                >
                  {(administrator) => (
                    <li className="tag-chip">
                      {slot(mode, "administrator.handle", administrator.handle)} ·{" "}
                      {slot(mode, "administrator.id", administrator.id)}
                    </li>
                  )}
                </RepeatList>
              </div>
              <form className="cell-panel-grant-fields" action="/admin/grant-role" method="post" onSubmit={noSubmit}>
                <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                <Field
                  mode={mode}
                  label={slot(mode, "admin_id_label", data.admin_id_label)}
                  name="admin_id"
                  kind="text"
                  required
                />
                <Field
                  mode={mode}
                  label={slot(mode, "role_name_label", data.role_name_label)}
                  name="role_id"
                  kind="text"
                  required
                />
                <Button className="w-fit" size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
              </form>
            </FluidBox>
          </section>
        </div>
      }
    />
  );
}

interface FieldProps {
  mode: Mode;
  label: string;
  name: string;
  kind: "text" | "email" | "password";
  required?: boolean;
}

/// One labelled input. A password input never carries a value, so no rendered page can echo one back.
function Field({ mode, label, name, kind, required = false }: FieldProps) {
  return (
    <label className="form-control">
      <span className="label-text">{label}</span>
      <input
        className="input input-bordered w-full"
        type={kind}
        autoComplete={kind === "password" ? "new-password" : "off"}
        required={required}
        name={name}
      />
    </label>
  );
}
