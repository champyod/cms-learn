import { endWhen, otherwise, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { Button } from "../components/Button.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

// The generation screen (ADR 0062). A teacher writes a brief, and the page says where the job is: each of
// the seven steps is marked from the artefacts the worker already wrote, so the page never invents a
// progress number and cannot disagree with the record.
//
// The state cell and the refusal are separate rows on purpose: a job that failed has both, and a reader
// needs the sentence the step refused with, not only the word "failed".

export type { GenerationJobRow, GenerateFixture } from "../fixtures.ts";
import type { GenerationJobRow, GenerateFixture } from "../fixtures.ts";

const placeholderJob: GenerationJobRow = {
  id: "0",
  task_id: "",
  state: "",
  refusal: "",
  has_refusal: false,
  steps_line: "",
  steps_done: "0/7",
};

export function AdminGenerate({ mode, data }: { mode: Mode; data: GenerateFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={<Body mode={mode} data={data} />}
    />
  );
}

function Body({ mode, data }: { mode: Mode; data: GenerateFixture }) {
  const liveShown = mode === "template" || data.has_live;
  const jobsShown = mode === "template" || data.has_jobs;
  return (
    <>
      <h1 className="text-2xl font-semibold tracking-tight">{slot(mode, "heading", data.heading)}</h1>
      <p className="mt-1 opacity-70">{slot(mode, "lede", data.lede)}</p>

      <section className="mt-10">
        <h2 className="text-xl font-semibold">{slot(mode, "new_heading", data.new_heading)}</h2>
        <form
          className="mt-4 grid max-w-sm gap-4"
          method="post"
          action={slot(mode, "action", data.action)}
          onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}
        >
          <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
          <label className="form-control">
            <span className="label-text">{slot(mode, "task_id_label", data.task_id_label)}</span>
            <input className="input input-bordered w-full" type="text" name="task_id" required />
          </label>
          <label className="form-control">
            <span className="label-text">{slot(mode, "task_version_label", data.task_version_label)}</span>
            <input className="input input-bordered w-full" type="text" name="task_version" required />
          </label>
          <label className="form-control">
            <span className="label-text">{slot(mode, "brief_label", data.brief_label)}</span>
            <textarea className="textarea textarea-bordered w-full" name="brief" rows={4} required />
          </label>
          <Button className="w-fit">{slot(mode, "submit_label", data.submit_label)}</Button>
        </form>
      </section>

      <section className="mt-10">
        <h2 className="text-xl font-semibold">{slot(mode, "jobs_heading", data.jobs_heading)}</h2>
        {mode === "template" ? (
          <>
            {when(mode, "has_live")}
            <p
              className="mt-4 text-sm opacity-70"
              id="generation-live"
              data-stream={slot(mode, "live_stream", data.live_stream)}
            >
              {slot(mode, "live_hint", data.live_hint)}
            </p>
            {endWhen(mode)}
            {when(mode, "has_jobs")}
            <RepeatList
              mode={mode}
              tag="div"
              className="mt-6 grid gap-4"
              alias="job"
              collection="jobs"
              items={data.jobs.length > 0 ? data.jobs : [placeholderJob]}
              placeholder={placeholderJob}
            >
              {(job) => (
                <article className="card border border-base-300 bg-base-200">
                  <div className="card-body gap-2">
                    <header className="flex items-center justify-between gap-3">
                      <span className="font-mono text-sm">{slot(mode, "job.task_id", job.task_id)}</span>
                      <span className="badge badge-outline">{slot(mode, "job.state", job.state)}</span>
                    </header>
                    <p className="text-sm opacity-70">
                      {slot(mode, "job.steps_done", job.steps_done)} ·{" "}
                      <span className="font-mono">{slot(mode, "job.steps_line", job.steps_line)}</span>
                    </p>
                    {when(mode, "job.has_refusal")}
                    <p className="text-sm text-error">
                      {slot(mode, "refusal_label", data.refusal_label)}: {slot(mode, "job.refusal", job.refusal)}
                    </p>
                    {endWhen(mode)}
                  </div>
                </article>
              )}
            </RepeatList>
            {otherwise(mode)}
            <p className="mt-4 opacity-70">{slot(mode, "empty_label", data.empty_label)}</p>
            {endWhen(mode)}
          </>
        ) : (
          <>
            {data.has_live && (
              <p className="mt-4 text-sm opacity-70" id="generation-live" data-stream={data.live_stream}>
                {data.live_hint}
              </p>
            )}
            {jobsShown && data.jobs.length > 0 ? (
              <div className="mt-6 grid gap-4">
                {data.jobs.map((job) => (
                  <article className="card border border-base-300 bg-base-200" key={job.id}>
                    <div className="card-body gap-2">
                      <header className="flex items-center justify-between gap-3">
                        <span className="font-mono text-sm">{job.task_id}</span>
                        <span className="badge badge-outline">{job.state}</span>
                      </header>
                      <p className="text-sm opacity-70">
                        {job.steps_done} · <span className="font-mono">{job.steps_line}</span>
                      </p>
                      {job.has_refusal ? (
                        <p className="text-sm text-error">
                          {data.refusal_label}: {job.refusal}
                        </p>
                      ) : null}
                    </div>
                  </article>
                ))}
              </div>
            ) : (
              <p className="mt-4 opacity-70">{data.empty_label}</p>
            )}
          </>
        )}
      </section>
      {mode === "template" && <script src="/static/generation.js" defer />}
    </>
  );
}
