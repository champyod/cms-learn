// The statement and its samples.
//
// `statementHtml` is produced by web/src/lib/markdown.ts, which escapes every character of the source
// before adding a tag, so there is no untrusted HTML to sanitise here — and the content gate refuses
// any statement the renderer would not fully account for. Samples come from the task's own
// `examples/N.in|out` files, the same ones `tools/check-references.sh` runs the reference against.
import type { TaskView } from "../lib/bank";
import { fill, type Copy } from "../lib/i18n";
import { Label, Panel } from "./ui";

export const StatementBody = ({ view }: { view: TaskView }) => (
  <div className="statement" dangerouslySetInnerHTML={{ __html: view.statementHtml }} />
);

export const SampleList = ({ view, copy }: { view: TaskView; copy: Copy }) => (
  <>
    <Label>{copy.samples}</Label>
    <div className="samples" style={{ marginTop: "var(--s-2)" }}>
      {view.samples.map((sample) => (
        <div className="sample" key={sample.index}>
          <div>
            <span className="label">{fill(copy.sampleN, { n: sample.index })} · {copy.sampleInput}</span>
            <pre>
              <code>{sample.input}</code>
            </pre>
          </div>
          <div>
            <span className="label">{fill(copy.sampleN, { n: sample.index })} · {copy.sampleOutput}</span>
            <pre>
              <code>{sample.output}</code>
            </pre>
          </div>
        </div>
      ))}
    </div>
  </>
);

export const StatementPanel = ({ view, copy }: { view: TaskView; copy: Copy }) => (
  <>
    <Panel>
      <StatementBody view={view} />
    </Panel>
    <Panel>
      <SampleList view={view} copy={copy} />
    </Panel>
  </>
);
