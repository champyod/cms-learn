import { slot, type Mode } from "../slots.ts";
import type { TaskFixture } from "../fixtures.ts";
import { Button } from "../components/Button.tsx";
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
        <>
          <h1 className="text-2xl font-semibold tracking-tight">
            {slot(mode, "task.title", data.title)}
          </h1>

          <h2 className="mt-3 text-sm font-semibold">{slot(mode, "task.limit_label", data.limit_label)}</h2>
          <table className="table table-sm mt-1 w-auto text-sm">
            <tbody>
              <tr className="border-b border-base-300">
                <th scope="row" className="py-1 pe-8 text-left font-normal opacity-70">
                  {slot(mode, "task.limits_time_label", data.limits_time_label)}
                </th>
                <td className="digits py-1 text-right">
                  {slot(mode, "task.time_ms", String(data.time_ms))} ms
                </td>
              </tr>
              <tr className="border-b border-base-300">
                <th scope="row" className="py-1 pe-8 text-left font-normal opacity-70">
                  {slot(mode, "task.limits_memory_label", data.limits_memory_label)}
                </th>
                <td className="digits py-1 text-right">
                  {slot(mode, "task.memory_used_mb", String(data.memory_used_mb))} MB
                </td>
              </tr>
              <tr className="border-b border-base-300">
                <th scope="row" className="py-1 pe-8 text-left font-normal opacity-70">
                  {slot(mode, "task.limits_reserved_label", data.limits_reserved_label)}
                </th>
                <td className="digits py-1 text-right">
                  {slot(mode, "task.memory_reserved_mb", String(data.memory_reserved_mb))} MB
                </td>
              </tr>
            </tbody>
          </table>

          {/* The recorded shell is split on the task page only: the statement and examples on the left,
              the editor and its verdict on the right, so a learner reads and types without scrolling
              past one to reach the other. Below the large breakpoint it stacks. */}
          <div className="mt-6 grid gap-8 lg:grid-cols-2">
            <div>
              <article className="prose max-w-none">
                <div dangerouslySetInnerHTML={{ __html: slot(mode, "task.statement", data.statement) }} />
              </article>

              <section className="mt-6">
                <h2 className="text-lg font-semibold">{slot(mode, "example_label", data.example_label)}</h2>
                <div className="mt-2 grid gap-3 sm:grid-cols-2">
                  <div>
                    <h3 className="text-sm font-semibold opacity-70">
                      {slot(mode, "task.sample_input_label", data.sample_input_label)}
                    </h3>
                    <pre className="mt-1 overflow-x-auto rounded border border-base-300 bg-base-200 p-3 text-sm">
                      {slot(mode, "task.example_input", data.example_input)}
                    </pre>
                  </div>
                  <div>
                    <h3 className="text-sm font-semibold opacity-70">
                      {slot(mode, "task.sample_output_label", data.sample_output_label)}
                    </h3>
                    <pre className="mt-1 overflow-x-auto rounded border border-base-300 bg-base-200 p-3 text-sm">
                      {slot(mode, "task.example_output", data.example_output)}
                    </pre>
                  </div>
                </div>
                <p className="mt-2 text-sm opacity-70">
                  {slot(mode, "task.sample_note", data.sample_note)}
                </p>
              </section>
            </div>

            {/* The editor follows the page rather than scrolling on its own: the column holds its place
                while the statement above scrolls past, so the code stays where the reader left it. It is
                a stick, not a pinned pane — below the large breakpoint the columns stack and it scrolls
                with everything else. */}
            <div className="lg:sticky lg:top-6 lg:self-start">
              <form
                id="submit-form"
                className="mt-0"
                method="post"
                action={slot(mode, "submit_action", "/tasks/" + data.task_id + "/submit")}
                onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}
              >
                <label className="mb-2 block text-sm font-medium" htmlFor="source">
                  {slot(mode, "source_label", data.source_label)}
                </label>
                <textarea
                  id="source"
                  name="source"
                  rows={16}
                  className="textarea textarea-bordered w-full font-mono text-sm"
                  spellCheck={false}
                  defaultValue={slot(mode, "task.starter_source", data.starter_source)}
                />
                {/* The island mounts here when its script loads. It replaces the textarea's presentation, never
                    the field: the name and value stay on the form. */}
                <div data-island="editor" data-field="source" hidden={mode === "template" ? undefined : true} />
              </form>
            </div>
          </div>

          {/* Submit floats above the page rather than sitting under the editor: on a long statement the
              button would otherwise be scrolled away from the code it submits. It carries `form`, so it
              submits the form it names without being inside it, and that works with no script at all. */}
          <button
            className="btn btn-primary fixed bottom-6 end-6 z-20 shadow-none"
            type="submit"
            form="submit-form"
            title={slot(mode, "submit_hint", data.submit_hint)}
          >
            {slot(mode, "submit_label", data.submit_label)}
            <kbd className="ms-2 hidden rounded border border-primary-content/30 px-1 text-xs sm:inline">
              Ctrl+Enter
            </kbd>
          </button>

          {/* Outside the form: the submission must never depend on the island loading. */}
          {mode === "template" && <script src="/static/island.js" defer />}

          {/* One stream per open page: the server pushes the fragment when the verdict write happens, and
              without JavaScript the page simply keeps the pending line it rendered. */}
          <div
            id="verdict-panel"
            data-stream={slot(mode, "verdict_stream_url", "/tasks/" + data.task_id + "/verdict/stream")}
          >
            <section className="mt-8" id="verdict">
              <p className="opacity-70">{slot(mode, "verdict_pending", data.verdict_pending)}</p>
              {/* The waiting state is drawn as the shape of what arrives: three lines where the verdict's
                  own lines will sit, so the panel does not jump when the stream replaces it. */}
              <div className="mt-2 grid gap-2" aria-hidden="true">
                <div className="skeleton h-3 w-32" />
                <div className="skeleton h-3 w-48" />
                <div className="skeleton h-3 w-40" />
              </div>
            </section>
          </div>
          {mode === "template" && <script src="/static/verdict.js" defer />}
        </>
      }
    />
  );
}
