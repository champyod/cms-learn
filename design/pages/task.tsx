import { slot, type Mode } from "../slots.ts";
import type { TaskFixture } from "../fixtures.ts";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";

// The task page. The form posts a plain `source` field, and that is the whole submission path: the editor
// island upgrades the textarea when JavaScript arrives, and when it does not the same field posts anyway.
// The fallback is not a separate code path — removing the island must leave a working form.



export function Task({ mode, data }: { mode: Mode; data: TaskFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.title}
      body={
        <div className="page-shell">
          <div className="page-head">
            <h1>{slot(mode, "task.title", data.title)}</h1>
            <dl className="flex flex-wrap gap-6 m-0 digits text-sm">
              <div className="flex gap-2">
                <dt className="opacity-65">{slot(mode, "task.limits_time_label", data.limits_time_label)}</dt>
                <dd className="m-0 font-bold">{slot(mode, "task.time_ms", String(data.time_ms))} ms</dd>
              </div>
              <div className="flex gap-2">
                <dt className="opacity-65">{slot(mode, "task.limits_memory_label", data.limits_memory_label)}</dt>
                <dd className="m-0 font-bold">{slot(mode, "task.memory_used_mb", String(data.memory_used_mb))} MB</dd>
              </div>
              <div className="flex gap-2">
                <dt className="opacity-65">{slot(mode, "task.limits_reserved_label", data.limits_reserved_label)}</dt>
                <dd className="m-0 font-bold">{slot(mode, "task.memory_reserved_mb", String(data.memory_reserved_mb))} MB</dd>
              </div>
            </dl>
          </div>

          <div className="split-asymmetric">
            <div className="grid gap-6">
              <FluidBox label={slot(mode, "task.title", data.title)}>
                <article className="prose max-w-none">
                  <div dangerouslySetInnerHTML={{ __html: slot(mode, "task.statement", data.statement) }} />
                </article>
              </FluidBox>

              <FluidBox label={slot(mode, "example_label", data.example_label)}>
                <div className="grid gap-4 sm:grid-cols-2">
                  <div>
                    <h3 className="m-0 mb-2 font-bold opacity-75">
                      {slot(mode, "task.sample_input_label", data.sample_input_label)}
                    </h3>
                    <pre className="m-0 overflow-x-auto bg-base-100 border border-[var(--border)] p-3">
                      {slot(mode, "task.example_input", data.example_input)}
                    </pre>
                  </div>
                  <div>
                    <h3 className="m-0 mb-2 font-bold opacity-75">
                      {slot(mode, "task.sample_output_label", data.sample_output_label)}
                    </h3>
                    <pre className="m-0 overflow-x-auto bg-base-100 border border-[var(--border)] p-3">
                      {slot(mode, "task.example_output", data.example_output)}
                    </pre>
                  </div>
                </div>
                <p className="m-0 mt-3 opacity-70">
                  {slot(mode, "task.sample_note", data.sample_note)}
                </p>
              </FluidBox>
            </div>

            <div className="lg:sticky lg:top-6 lg:self-start grid gap-6">
              <FluidBox label={slot(mode, "source_label", data.source_label)}>
                <form
                  id="submit-form"
                  className="grid gap-4"
                  method="post"
                  action={slot(mode, "submit_action", "/tasks/" + data.task_id + "/submit")}
                  onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}
                >
                  <label className="sr-only" htmlFor="source">
                    {slot(mode, "source_label", data.source_label)}
                  </label>
                  <textarea
                    id="source"
                    name="source"
                    rows={16}
                    className="w-full bg-base-100 border border-[var(--border-strong)] p-3 font-mono outline-none focus:border-[var(--accent)]"
                    spellCheck={false}
                    defaultValue={slot(mode, "task.starter_source", data.starter_source)}
                  />
                  <div data-island="editor" data-field="source" hidden={mode === "template" ? undefined : true} />
                  <div className="flex flex-wrap items-center justify-between gap-4">
                    <button
                      className="tui-btn tui-btn-primary"
                      type="submit"
                      title={slot(mode, "submit_hint", data.submit_hint)}
                    >
                      {slot(mode, "submit_label", data.submit_label)}
                      <kbd className="hidden sm:inline opacity-75">Ctrl+Enter</kbd>
                    </button>
                  </div>
                </form>
              </FluidBox>

              <FluidBox label={slot(mode, "verdict_pending", data.verdict_pending)}>
                <div
                  id="verdict-panel"
                  data-stream={slot(mode, "verdict_stream_url", "/tasks/" + data.task_id + "/verdict/stream")}
                >
                  <section id="verdict">
                    <p className="m-0 opacity-70">{slot(mode, "verdict_pending", data.verdict_pending)}</p>
                    <div className="mt-3 grid gap-2" aria-hidden="true">
                      <div className="skeleton h-4 w-32" />
                      <div className="skeleton h-4 w-48" />
                      <div className="skeleton h-4 w-40" />
                    </div>
                  </section>
                </div>
              </FluidBox>
            </div>
          </div>

          {mode === "template" && <script src="/static/island.js" defer />}
          {mode === "template" && <script src="/static/verdict.js" defer />}
        </div>
      }
    />
  );
}
