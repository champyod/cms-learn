// The all-tasks page: one list, two filters, and the sentence a learner reads when the two empty it.
//
// The rungs the filter offers are the rows the shell's meter draws (the server reads both from the same
// level table), so this page holds no copy of a band: the words and the numbers arrive in the model.
import { useState } from "react";
import { endWhen, otherwise, slot, when, type Mode } from "../slots.ts";
import type {
  DifficultySquare,
  EmptySuggestion,
  LevelChoice,
  PageLink,
  TaskListFixture,
  TaskListRow,
  TopicChoice,
  TopicTag,
} from "../fixtures.ts";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { RepeatList } from "../repeat.tsx";
import { Layout } from "./layout.tsx";

const placeholderTask: TaskListRow = {
  id: "t",
  title: "",
  difficulty: 0,
  difficulty_squares: [
    { id: "0", is_filled: false },
    { id: "1", is_filled: false },
    { id: "2", is_filled: false },
    { id: "3", is_filled: false },
    { id: "4", is_filled: false },
  ],
  topics: [{ id: "t", label: "" }],
  is_attempted: false,
  is_solved: false,
};
const placeholderRung: LevelChoice = { id: "r", title: "", band: "", value: "", is_chosen: false };
const placeholderTopic: TopicChoice = { id: "t", label: "", is_chosen: true, href: "/tasks" };
const placeholderSquare: DifficultySquare = { id: "0", is_filled: false };
const placeholderTag: TopicTag = { id: "t", label: "" };
const placeholderSuggestion: EmptySuggestion = { id: "s", label: "", href: "" };
const placeholderPage: PageLink = { id: "p", label: "", href: "", is_current: false };

function Pager({ mode, data }: { mode: Mode; data: TaskListFixture }) {
  return (
    <nav className="mt-6 flex flex-wrap items-center gap-1 text-sm" aria-label={slot(mode, "pager_label", "pager")}>
      <a className="btn btn-ghost btn-sm" href={slot(mode, "pager_previous_href", data.pager_previous_href)}>
        {slot(mode, "pager_previous_label", data.pager_previous_label)}
      </a>
      <RepeatList
        mode={mode}
        tag="span"
        className="flex items-center gap-1"
        alias="page"
        collection="pager_pages"
        items={data.pager_pages}
        placeholder={placeholderPage}
      >
        {(page) => (
          <span>
            {mode === "template" ? (
              <>
                {when(mode, "page.is_current")}
                <span className="btn btn-sm pointer-events-none border border-base-300 bg-base-200 digits">
                  {slot(mode, "page.label", page.label)}
                </span>
                {otherwise(mode)}
                <a className="btn btn-ghost btn-sm digits" href={slot(mode, "page.href", page.href)}>
                  {slot(mode, "page.label", page.label)}
                </a>
                {endWhen(mode)}
              </>
            ) : page.is_current ? (
              <span className="btn btn-sm pointer-events-none border border-base-300 bg-base-200 digits">
                {slot(mode, "page.label", page.label)}
              </span>
            ) : (
              <a className="btn btn-ghost btn-sm digits" href={slot(mode, "page.href", page.href)}>
                {slot(mode, "page.label", page.label)}
              </a>
            )}
          </span>
        )}
      </RepeatList>
      <a className="btn btn-ghost btn-sm" href={slot(mode, "pager_next_href", data.pager_next_href)}>
        {slot(mode, "pager_next_label", data.pager_next_label)}
      </a>
    </nav>
  );
}

function EmptyResult({ mode, data }: { mode: Mode; data: TaskListFixture }) {
  const suggestions = mode === "template" ? data.empty_suggestions : data.has_suggestions ? data.empty_suggestions : [];
  return (
    <>
      <p className="mt-6 opacity-70">{slot(mode, "empty_label", data.empty_label)}</p>
      {when(mode, "has_suggestions")}
      <RepeatList
        mode={mode}
        tag="ul"
        className="mt-2 flex flex-wrap gap-4 text-sm"
        alias="suggestion"
        collection="empty_suggestions"
        items={suggestions}
        placeholder={placeholderSuggestion}
      >
        {(suggestion) => (
          <li>
            <a className="link link-hover text-primary" href={slot(mode, "suggestion.href", suggestion.href)}>
              {slot(mode, "suggestion.label", suggestion.label)}
            </a>
          </li>
        )}
      </RepeatList>
      {endWhen(mode)}
    </>
  );
}

function RowState({ mode, task, data }: { mode: Mode; task: TaskListRow; data: TaskListFixture }) {
  if (mode === "template") {
    return (
      <>
        {when(mode, "task.is_solved")}
        <span className="text-xs text-success">{"✓ "}{slot(mode, "solved_label", data.solved_label)}</span>
        {endWhen(mode)}
        {when(mode, "not task.is_solved")}
        {when(mode, "task.is_attempted")}
        <span className="text-xs opacity-70">{"· "}{slot(mode, "attempted_label", data.attempted_label)}</span>
        {endWhen(mode)}
        {endWhen(mode)}
      </>
    );
  }
  if (task.is_solved) {
    return <span className="text-xs text-success">{"✓ "}{slot(mode, "solved_label", data.solved_label)}</span>;
  }
  if (task.is_attempted) {
    return <span className="text-xs opacity-70">{"· "}{slot(mode, "attempted_label", data.attempted_label)}</span>;
  }
  return null;
}

function TopicTags({ mode, task }: { mode: Mode; task: TaskListRow }) {
  return (
    <RepeatList
      mode={mode}
      tag="ul"
      className="mt-1 flex flex-wrap gap-1"
      alias="tag"
      collection="task.topics"
      items={task.topics}
      placeholder={placeholderTag}
    >
      {(tag) => (
        <li className="tag-chip">{slot(mode, "tag.label", tag.label)}</li>
      )}
    </RepeatList>
  );
}

export function Tasks({ mode, data }: { mode: Mode; data: TaskListFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="page-shell">
          <Body mode={mode} data={data} />
        </div>
      }
    />
  );
}

function Body({ mode, data }: { mode: Mode; data: TaskListFixture }) {
  const params = new URLSearchParams(mode === "template" ? "" : window.location.search);
  const level = params.get("level") ?? "";
  const [chosenTopics, setChosenTopics] = useState<string[]>(() => {
    if (mode === "template") {
      return [];
    }
    const fromQuery: string[] = [];
    params.forEach((value, key) => {
      if (key.startsWith("topic:") && value !== "") {
        fromQuery.push(key.slice("topic:".length));
      } else if (key === "topic" && value !== "") {
        fromQuery.push(value);
      }
    });
    return fromQuery.length > 0 ? fromQuery : data.topics.filter((topic) => topic.is_chosen).map((topic) => topic.id);
  });
  const setLevel = (value: string) => {
    const next = new URLSearchParams(window.location.search);
    if (value === "") {
      next.delete("level");
    } else {
      next.set("level", value);
    }
    window.location.search = next.toString();
  };
  const toggleTopic = (id: string) => {
    setChosenTopics((current) =>
      current.includes(id) ? current.filter((topic) => topic !== id) : [...current, id],
    );
  };
  const stage = params.get("stage");
  const hasStage = stage !== null && stage !== "";
  const showStage = mode === "template" || hasStage;
  const chosenList = mode === "template" ? data.topics.filter((topic) => topic.is_chosen) : data.topics.filter((topic) => chosenTopics.includes(topic.id));
  const unchosenList = mode === "template" ? data.topics.filter((topic) => !topic.is_chosen) : data.topics.filter((topic) => !chosenTopics.includes(topic.id));
  const activeTopicsLine = mode === "template" ? data.topics_line : chosenList.length > 0 ? chosenList.map((topic) => topic.id).join(", ") : data.topics_line;
  const tasks =
    mode === "template"
      ? data.tasks
      : data.tasks.filter(
          (task) => chosenTopics.length === 0 || chosenTopics.some((topic) => task.topics.some((tag) => tag.id === topic)),
        );

  return (
    <>
      <div className="page-head">
        <h1>{slot(mode, "heading", data.heading)}</h1>
        <p>{slot(mode, "lede", data.lede)}</p>
      </div>

      {showStage && (
        <p className="mb-4 text-sm opacity-70">{slot(mode, "stage_note", data.stage_note)}</p>
      )}

      <div className="tasks-shell">
        <form className="grid gap-5 border-b lg:border-b-0 lg:border-r border-[var(--border)] pb-6 lg:pb-0 lg:pr-6" action="/tasks" method="get" onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}>
          {showStage && (
            <>
              <input type="hidden" name="track" value={slot(mode, "stage_track", "t")} />
              <input type="hidden" name="stage" value={slot(mode, "stage_id", "s")} />
            </>
          )}

          <fieldset className="grid gap-2">
            <legend className="text-sm font-semibold">{slot(mode, "level_label", data.level_label)}</legend>
            <RepeatList
              mode={mode}
              tag="ul"
              className="grid gap-1.5 text-sm list-none p-0 m-0"
              alias="rung"
              collection="levels"
              items={data.levels}
              placeholder={placeholderRung}
            >
              {(rung) => (
                <li>
                  <label className="flex items-center gap-2 cursor-pointer">
                    <input
                      type="radio"
                      name="level"
                      value={slot(mode, "rung.value", rung.value)}
                      checked={mode === "template" ? undefined : rung.is_chosen}
                      onChange={mode === "template" ? undefined : () => setLevel(rung.is_chosen ? "" : rung.value)}
                    />
                    <span>{slot(mode, "rung.title", rung.title)} <span className="digits opacity-60">({slot(mode, "rung.band", rung.band)})</span></span>
                  </label>
                </li>
              )}
            </RepeatList>
            <label className="flex items-center gap-2 text-sm cursor-pointer">
              <input
                type="radio"
                name="level"
                value=""
                checked={mode === "template" ? undefined : level === ""}
                onChange={mode === "template" ? undefined : () => setLevel("")}
              />
              {slot(mode, "any_level_label", data.any_level_label)}
            </label>
          </fieldset>

          <fieldset className="grid gap-2">
            <legend className="text-sm font-semibold">{slot(mode, "topics_label", data.topics_label)}</legend>
            <RepeatList
              mode={mode}
              tag="ul"
              className="flex flex-wrap gap-1.5 text-sm list-none p-0 m-0"
              alias="token"
              collection="chosen_topics"
              items={chosenList}
              placeholder={placeholderTopic}
            >
              {(topic) => (
                <li>
                  <input
                    type="hidden"
                    name={"topic:" + slot(mode, "token.id", topic.id)}
                    value="on"
                  />
                  <a
                    className="tag-chip is-selected"
                    href={slot(mode, "token.href", "/tasks")}
                    onClick={
                      mode === "design"
                        ? (event) => {
                            event.preventDefault();
                            toggleTopic(topic.id);
                          }
                        : undefined
                    }
                  >
                    {slot(mode, "token.label", topic.label)}
                    <span aria-hidden="true">&times;</span>
                  </a>
                </li>
              )}
            </RepeatList>
            <RepeatList
              mode={mode}
              tag="ul"
              className="grid gap-1.5 text-sm list-none p-0 m-0"
              alias="topic"
              collection="unchosen_topics"
              items={unchosenList}
              placeholder={placeholderTopic}
            >
              {(topic) => (
                <li>
                  <label className="flex items-start gap-2 cursor-pointer">
                    <input
                      type="checkbox"
                      is-="checkbox"
                      name={"topic:" + slot(mode, "topic.id", topic.id)}
                      value="on"
                      checked={mode === "template" ? undefined : chosenTopics.includes(topic.id)}
                      onChange={mode === "template" ? undefined : () => toggleTopic(topic.id)}
                    />
                    <span>{slot(mode, "topic.label", topic.label)}</span>
                  </label>
                </li>
              )}
            </RepeatList>
          </fieldset>

          <Button className="justify-self-start" size="sm">
            {slot(mode, "apply_label", data.apply_label)}
          </Button>
        </form>

        <div>
          <p className="mb-4 text-sm opacity-70">
            {slot(mode, "current_label", data.current_label)}:{" "}
            {slot(mode, "filter_level_name", data.filter_level_name)} &middot;{" "}
            {slot(mode, "topics_line", activeTopicsLine)}
          </p>

          {mode === "template" ? (
            <>
              {when(mode, "has_tasks")}
              <FluidBox label={slot(mode, "heading", data.heading)}>
                <table className="data-table">
                  <thead>
                    <tr>
                      <th scope="col">{slot(mode, "task_label", data.heading)}</th>
                      <th scope="col" className="num w-36">{slot(mode, "difficulty_label", data.difficulty_label)}</th>
                    </tr>
                  </thead>
                  <RepeatList
                    mode={mode}
                    tag="tbody"
                    alias="task"
                    collection="tasks"
                    items={data.tasks}
                    placeholder={placeholderTask}
                  >
                    {(task) => (
                      <tr>
                        <td>
                          <a className="link link-hover font-medium" href={"/tasks/" + slot(mode, "task.id", task.id)}>
                            {slot(mode, "task.title", task.title)}
                          </a>{" "}
                          <RowState mode={mode} task={task} data={data} />
                          <TopicTags mode={mode} task={task} />
                        </td>
                        <td className="num">
                          <span className="flex items-center justify-end gap-2">
                            <span className="digits opacity-75">
                              {slot(mode, "task.difficulty", String(task.difficulty))}
                            </span>
                            <RepeatList
                              mode={mode}
                              tag="span"
                              className="flex items-end gap-0.5"
                              alias="square"
                              collection="task.difficulty_squares"
                              items={task.difficulty_squares}
                              placeholder={placeholderSquare}
                            >
                              {(square) => (
                                <span className="h-2 w-2 rounded-sm border border-base-content/25">
                                  {mode === "template" ? (
                                    <>
                                      {when(mode, "square.is_filled")}
                                      <span className="block h-full w-full rounded-sm bg-primary" />
                                      {endWhen(mode)}
                                    </>
                                  ) : (
                                    square.is_filled && (
                                      <span className="block h-full w-full rounded-sm bg-primary" />
                                    )
                                  )}
                                </span>
                              )}
                            </RepeatList>
                          </span>
                        </td>
                      </tr>
                    )}
                  </RepeatList>
                </table>
              </FluidBox>
              {when(mode, "has_pager")}
              <Pager mode={mode} data={data} />
              {endWhen(mode)}
              {otherwise(mode)}
              <EmptyResult mode={mode} data={data} />
              {endWhen(mode)}
            </>
          ) : tasks.length > 0 ? (
            <FluidBox label={slot(mode, "heading", data.heading)}>
              <table className="data-table">
                <thead>
                  <tr>
                    <th scope="col">{slot(mode, "task_label", data.heading)}</th>
                    <th scope="col" className="num w-36">{slot(mode, "difficulty_label", data.difficulty_label)}</th>
                  </tr>
                </thead>
                <tbody>
                  {tasks.map((task) => (
                    <tr key={task.id}>
                      <td>
                        <a className="link link-hover font-medium" href={"/tasks/" + task.id}>
                          {task.title}
                        </a>{" "}
                        <RowState mode={mode} task={task} data={data} />
                        <TopicTags mode={mode} task={task} />
                      </td>
                      <td className="num">
                        <span className="flex items-center justify-end gap-2">
                          <span className="digits opacity-75">{task.difficulty}</span>
                          <span className="flex items-end gap-0.5">
                            {task.difficulty_squares.map((square) => (
                              <span
                                key={square.id}
                                className="h-2 w-2 rounded-sm border border-base-content/25"
                              >
                                {square.is_filled && (
                                  <span className="block h-full w-full rounded-sm bg-primary" />
                                )}
                              </span>
                            ))}
                          </span>
                        </span>
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </FluidBox>
          ) : (
            <EmptyResult mode={mode} data={data} />
          )}
          {mode === "design" && data.has_pager && <Pager mode={mode} data={data} />}
        </div>
      </div>
    </>
  );
}
