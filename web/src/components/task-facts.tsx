// The task view's facts, in one place: every value here comes from the bank, never from a literal in
// the page. Adding a fact means adding it once and both screens that use this block get it.
import type { TaskView } from "../lib/bank";
import { checkerLabel, originLabel, statusLabel, type Copy } from "../lib/i18n";
import { Chip, Label } from "./ui";

export const StatusChip = ({ view, copy }: { view: TaskView; copy: Copy }) => {
  const tone = view.servable ? "accent" : view.status === "rejected" ? "bad" : "warn";
  return <Chip tone={tone}>{statusLabel(view.status, copy)}</Chip>;
};

export const FactsList = ({ view, copy }: { view: TaskView; copy: Copy }) => (
  <>
    <Label>{copy.taskFacts}</Label>
    <dl className="facts">
      <div>
        <dt>{copy.difficulty}</dt>
        <dd className="mono-num">{view.difficulty}</dd>
      </div>
      <div>
        <dt>{copy.timeLimit}</dt>
        <dd className="mono-num">{view.limits.timeMs} ms</dd>
      </div>
      <div>
        <dt>{copy.memoryLimit}</dt>
        <dd className="mono-num">{view.limits.memoryMb} MB</dd>
      </div>
      <div>
        <dt>{copy.checker}</dt>
        <dd>{checkerLabel(view.checker.kind, copy)}</dd>
      </div>
      <div>
        <dt>{copy.origin}</dt>
        <dd>{originLabel(view.origin.kind, copy)}</dd>
      </div>
      <div>
        <dt>{copy.topics}</dt>
        <dd className="row tight">
          {view.topics.map((topic) => (
            <Chip key={topic.id}>{topic.label}</Chip>
          ))}
        </dd>
      </div>
    </dl>
  </>
);
