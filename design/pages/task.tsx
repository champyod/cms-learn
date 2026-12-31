import { useEffect, useState } from "react";
import { slot, type Mode } from "../slots.ts";
import { taskLanguages, type TaskFixture, type TaskLanguageOption, type TaskSampleFixture } from "../fixtures.ts";
import { CodeScratchpad } from "../components/CodeScratchpad.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";

// The task workspace. The form posts a plain `source` field, and that is the whole submission path: the editor
// island upgrades the textarea when JavaScript arrives, and when it does not the same field posts anyway.
// The Run action is UI-only in the design preview; live execution will run on the server-side nsjail sandbox
// (ADR 0096), never inside the browser via WebAssembly.

function SampleCard({
  sample,
  index,
  data,
  isCopied,
  onCopy,
  onLoad,
}: {
  sample: TaskSampleFixture;
  index: number;
  data: TaskFixture;
  isCopied: boolean;
  onCopy: (id: string, text: string) => void;
  onLoad: (sampleId: string) => void;
}) {
  return (
    <div className="task-sample-block">
      <div className="task-sample-head">
        <span className="font-bold digits">
          {index + 1}. {sample.label}
        </span>
        <div className="task-sample-actions">
          <button
            type="button"
            className="task-mini-btn"
            onClick={() => onCopy(sample.id, sample.input)}
          >
            {isCopied ? data.copied_label : data.copy_label}
          </button>
          <button
            type="button"
            className="task-mini-btn is-accent"
            onClick={() => onLoad(sample.id)}
          >
            {data.load_sample_label}
          </button>
        </div>
      </div>
      <div className="task-io-grid">
        <div className="task-io-cell">
          <span className="task-io-label">{data.sample_input_label}</span>
          <pre className="task-pre">{sample.input}</pre>
        </div>
        <div className="task-io-cell">
          <span className="task-io-label">{data.sample_output_label}</span>
          <pre className="task-pre">{sample.output}</pre>
        </div>
      </div>
      {sample.note !== "" && <p className="task-sample-note">{sample.note}</p>}
    </div>
  );
}

function TaskWorkspaceDesign({ data }: { data: TaskFixture }) {
  const samples = data.samples;
  const firstSampleId = samples[0]?.id ?? "custom";

  const [languageId, setLanguageId] = useState<string>(taskLanguages[0].id);
  const [source, setSource] = useState<string>(data.starter_by_family.cpp);
  const [resetToken, setResetToken] = useState<number>(0);
  const [activeTab, setActiveTab] = useState<string>(firstSampleId);
  const [customInput, setCustomInput] = useState<string>(samples[0]?.input ?? "");
  const [copiedId, setCopiedId] = useState<string>("");
  const [runnerNotice, setRunnerNotice] = useState<string>(data.runner_notice_idle);
  const [runnerTouched, setRunnerTouched] = useState<boolean>(false);

  useEffect(() => {
    const selectedLang = taskLanguages.find((item) => item.id === languageId) ?? taskLanguages[0];
    setSource(data.starter_by_family[selectedLang.family]);
    setResetToken((token) => token + 1);
    setActiveTab(data.samples[0]?.id ?? "custom");
    setCustomInput(data.samples[0]?.input ?? "");
    setRunnerNotice(data.runner_notice_idle);
    setRunnerTouched(false);
    // Reset workspace state cleanly when navigating to a different task slug.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [data.task_id]);

  const activeLanguage: TaskLanguageOption =
    taskLanguages.find((item) => item.id === languageId) ?? taskLanguages[0];
  const activeSample = samples.find((sample) => sample.id === activeTab);

  const handleLanguageChange = (nextId: string) => {
    const nextLang = taskLanguages.find((item) => item.id === nextId);
    if (nextLang === undefined) {
      return;
    }
    const prevStarter = data.starter_by_family[activeLanguage.family];
    setLanguageId(nextId);
    if (source.trim() === "" || source === prevStarter) {
      setSource(data.starter_by_family[nextLang.family]);
      setResetToken((token) => token + 1);
    }
  };

  const handleReset = () => {
    setSource(data.starter_by_family[activeLanguage.family]);
    setResetToken((token) => token + 1);
  };

  const handleCopy = (id: string, text: string) => {
    if (typeof navigator !== "undefined" && navigator.clipboard !== undefined) {
      navigator.clipboard.writeText(text).catch(() => {});
    }
    setCopiedId(id);
    window.setTimeout(() => {
      setCopiedId((current) => (current === id ? "" : current));
    }, 1500);
  };

  const handleLoadSample = (sampleId: string) => {
    setActiveTab(sampleId);
    setRunnerNotice(data.runner_notice_idle);
    setRunnerTouched(false);
  };

  const handleRunPreview = () => {
    setRunnerNotice(data.runner_notice_ui_only);
    setRunnerTouched(true);
    if (activeTab === "verdict") {
      setActiveTab(firstSampleId);
    }
  };

  const handleSubmitPreview = () => {
    setActiveTab("verdict");
    setRunnerNotice(data.verdict_pending);
    setRunnerTouched(false);
  };

  return (
    <div className="page-shell task-page-shell">
      <div className="task-head">
        <div className="task-head-main">
          <a href="/tasks" className="task-back-link">
            ← {data.back_label}
          </a>
          <div className="task-title-row">
            <h1>{data.title}</h1>
            <span is-="badge" cap-="round" variant-="foreground0" className="task-difficulty-badge digits">
              {data.difficulty}
            </span>
          </div>
          {data.topics.length > 0 && (
            <ul className="task-topic-list">
              {data.topics.map((topic) => (
                <li key={topic.id}>
                  <a href={`/tasks?topic:${topic.id}=on`} className="tag-chip">
                    {topic.label}
                  </a>
                </li>
              ))}
            </ul>
          )}
        </div>

        <dl className="cell-rule-facts task-limits digits">
          <div className="cell-rule-fact">
            <dt>{data.limits_time_label}</dt>
            <dd>{data.time_ms} ms</dd>
          </div>
          <div className="cell-rule-fact">
            <dt>{data.limits_memory_label}</dt>
            <dd>{data.memory_used_mb} MB</dd>
          </div>
          <div className="cell-rule-fact">
            <dt>{data.limits_reserved_label}</dt>
            <dd>{data.memory_reserved_mb} MB</dd>
          </div>
        </dl>
      </div>

      <div className="task-workspace">
        <div className="task-statement-pane">
          <FluidBox label={data.title} staticBorder>
            <article className="task-statement">
              <div dangerouslySetInnerHTML={{ __html: data.statement }} />
            </article>
          </FluidBox>

          <FluidBox label={data.example_label} staticBorder>
            <div className="cell-stack">
              {samples.map((sample, index) => (
                <SampleCard
                  key={sample.id}
                  sample={sample}
                  index={index}
                  data={data}
                  isCopied={copiedId === sample.id}
                  onCopy={handleCopy}
                  onLoad={handleLoadSample}
                />
              ))}
            </div>
          </FluidBox>
        </div>

        <div className="task-editor-pane">
          <FluidBox label={data.source_label} staticBorder>
            <form
              id="submit-form"
              className="task-editor-form"
              method="post"
              action={"/tasks/" + data.task_id + "/submit"}
              onSubmit={(event) => {
                event.preventDefault();
                handleSubmitPreview();
              }}
            >
              <div className="task-toolbar">
                <label className="task-lang-field" htmlFor="language">
                  <span className="task-toolbar-label">{data.language_label}</span>
                  <select
                    id="language"
                    name="language"
                    className="task-lang-select"
                    value={languageId}
                    onChange={(event) => handleLanguageChange(event.target.value)}
                  >
                    {taskLanguages.map((lang) => (
                      <option key={lang.id} value={lang.id}>
                        {lang.label}
                      </option>
                    ))}
                  </select>
                </label>

                <button
                  type="button"
                  className="task-mini-btn"
                  onClick={handleReset}
                >
                  {data.reset_label}
                </button>
              </div>

              <label className="sr-only" htmlFor="source">
                {data.source_label}
              </label>
              <textarea id="source" name="source" value={source} readOnly hidden />

              <CodeScratchpad
                value={source}
                language={languageId}
                resetToken={resetToken}
                ariaLabel={data.source_label}
                onChange={setSource}
                onSubmitShortcut={handleSubmitPreview}
              />

              <div className="task-action-bar">
                <button
                  type="button"
                  className="tui-btn tui-btn-outline"
                  onClick={handleRunPreview}
                  title={data.run_hint}
                >
                  ▶ {data.run_label}
                </button>
                <button
                  className="tui-btn tui-btn-primary"
                  type="submit"
                  title={data.submit_hint}
                >
                  {data.submit_label}
                  <kbd className="task-kbd">Ctrl+Enter</kbd>
                </button>
              </div>
            </form>
          </FluidBox>

          <FluidBox label={data.runner_heading} staticBorder>
            <div className="task-tabs" role="tablist" aria-label={data.runner_heading}>
              {samples.map((sample) => (
                <button
                  key={sample.id}
                  type="button"
                  role="tab"
                  aria-selected={activeTab === sample.id}
                  className={activeTab === sample.id ? "task-tab is-active" : "task-tab"}
                  onClick={() => setActiveTab(sample.id)}
                >
                  {sample.label}
                </button>
              ))}
              <button
                type="button"
                role="tab"
                aria-selected={activeTab === "custom"}
                className={activeTab === "custom" ? "task-tab is-active" : "task-tab"}
                onClick={() => setActiveTab("custom")}
              >
                {data.custom_tab_label}
              </button>
              <button
                type="button"
                role="tab"
                aria-selected={activeTab === "verdict"}
                className={activeTab === "verdict" ? "task-tab is-active" : "task-tab"}
                onClick={() => setActiveTab("verdict")}
              >
                {data.verdict_tab_label}
              </button>
            </div>

            {activeTab === "custom" ? (
              <div className="task-runner-body">
                <label className="task-io-cell" htmlFor="custom-stdin">
                  <span className="task-io-label">{data.custom_input_label}</span>
                  <textarea
                    id="custom-stdin"
                    name="custom_stdin"
                    className="task-stdin-textarea"
                    rows={5}
                    spellCheck={false}
                    placeholder={data.custom_input_placeholder}
                    value={customInput}
                    onChange={(event) => setCustomInput(event.target.value)}
                  />
                </label>
                <div className="task-io-cell">
                  <span className="task-io-label">{data.stdout_label}</span>
                  <div className={runnerTouched ? "task-output-notice is-warn" : "task-output-notice"}>
                    {runnerNotice}
                  </div>
                </div>
              </div>
            ) : activeTab === "verdict" ? (
              <div
                id="verdict-panel"
                className="task-runner-body"
                data-stream={"/tasks/" + data.task_id + "/verdict/stream"}
              >
                <section id="verdict">
                  <p className="m-0 text-muted">{data.verdict_pending}</p>
                  <div className="task-verdict-skeleton" aria-hidden="true">
                    <div className="skeleton h-4 w-32" />
                    <div className="skeleton h-4 w-48" />
                    <div className="skeleton h-4 w-40" />
                  </div>
                </section>
              </div>
            ) : activeSample !== undefined ? (
              <div className="task-runner-body">
                <div className="task-io-grid">
                  <div className="task-io-cell">
                    <span className="task-io-label">{data.sample_input_label}</span>
                    <pre className="task-pre">{activeSample.input}</pre>
                  </div>
                  <div className="task-io-cell">
                    <span className="task-io-label">{data.expected_label}</span>
                    <pre className="task-pre">{activeSample.output}</pre>
                  </div>
                </div>
                <div className="task-io-cell">
                  <span className="task-io-label">{data.stdout_label}</span>
                  <div className={runnerTouched ? "task-output-notice is-warn" : "task-output-notice"}>
                    {runnerNotice}
                  </div>
                </div>
              </div>
            ) : null}
          </FluidBox>
        </div>
      </div>
    </div>
  );
}

export function Task({ mode, data }: { mode: Mode; data: TaskFixture }) {
  if (mode === "design") {
    return (
      <Layout
        mode={mode}
        site_name={data.site_name}
        heading={data.title}
        body={<TaskWorkspaceDesign data={data} />}
      />
    );
  }

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.title}
      body={
        <div className="page-shell task-page-shell">
          <div className="task-head">
            <div className="task-head-main">
              <a href="/tasks" className="task-back-link">
                ← {slot(mode, "back_label", data.back_label)}
              </a>
              <div className="task-title-row">
                <h1>{slot(mode, "task.title", data.title)}</h1>
                <span is-="badge" cap-="round" variant-="foreground0" className="task-difficulty-badge digits">
                  {slot(mode, "task.difficulty", String(data.difficulty))}
                </span>
              </div>
            </div>
            <dl className="cell-rule-facts task-limits digits">
              <div className="cell-rule-fact">
                <dt>{slot(mode, "task.limits_time_label", data.limits_time_label)}</dt>
                <dd>{slot(mode, "task.time_ms", String(data.time_ms))} ms</dd>
              </div>
              <div className="cell-rule-fact">
                <dt>{slot(mode, "task.limits_memory_label", data.limits_memory_label)}</dt>
                <dd>{slot(mode, "task.memory_used_mb", String(data.memory_used_mb))} MB</dd>
              </div>
              <div className="cell-rule-fact">
                <dt>{slot(mode, "task.limits_reserved_label", data.limits_reserved_label)}</dt>
                <dd>{slot(mode, "task.memory_reserved_mb", String(data.memory_reserved_mb))} MB</dd>
              </div>
            </dl>
          </div>

          <div className="task-workspace">
            <div className="task-statement-pane">
              <FluidBox label={slot(mode, "task.title", data.title)}>
                <article className="task-statement">
                  <div dangerouslySetInnerHTML={{ __html: slot(mode, "task.statement", data.statement) }} />
                </article>
              </FluidBox>

              <FluidBox label={slot(mode, "example_label", data.example_label)}>
                <div className="task-io-grid">
                  <div className="task-io-cell">
                    <span className="task-io-label">
                      {slot(mode, "task.sample_input_label", data.sample_input_label)}
                    </span>
                    <pre className="task-pre">
                      {slot(mode, "task.example_input", data.example_input)}
                    </pre>
                  </div>
                  <div className="task-io-cell">
                    <span className="task-io-label">
                      {slot(mode, "task.sample_output_label", data.sample_output_label)}
                    </span>
                    <pre className="task-pre">
                      {slot(mode, "task.example_output", data.example_output)}
                    </pre>
                  </div>
                </div>
                <p className="task-sample-note">
                  {slot(mode, "task.sample_note", data.sample_note)}
                </p>
              </FluidBox>
            </div>

            <div className="task-editor-pane">
              <FluidBox label={slot(mode, "source_label", data.source_label)}>
                <form
                  id="submit-form"
                  className="task-editor-form"
                  method="post"
                  action={slot(mode, "submit_action", "/tasks/" + data.task_id + "/submit")}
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
                  <div data-island="editor" data-field="source" />
                  <div className="task-action-bar">
                    <button
                      className="tui-btn tui-btn-primary"
                      type="submit"
                      title={slot(mode, "submit_hint", data.submit_hint)}
                    >
                      {slot(mode, "submit_label", data.submit_label)}
                      <kbd className="task-kbd">Ctrl+Enter</kbd>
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
                    <p className="m-0 text-muted">{slot(mode, "verdict_pending", data.verdict_pending)}</p>
                  </section>
                </div>
              </FluidBox>
            </div>
          </div>

          <script src="/static/island.js" defer />
          <script src="/static/verdict.js" defer />
        </div>
      }
    />
  );
}
