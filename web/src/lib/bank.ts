// The content bank, read once and read loudly.
//
// `content/` is the single source of truth (repo AGENTS.md): no page may hardcode a task, a topic
// label, a limit or a statement. This module is the only reader of that directory, and it takes its
// root as an argument so a fixture bank can prove the same code path without a second mode.
//
// Nothing here is permissive. A task.json missing a field the view renders, a statement file that
// does not exist for a locale the task claims, an example without its `.out` — each throws a
// `BankError` naming the file, because the alternative is a page that renders a blank column a
// student reads as "no limit".
import { existsSync, readFileSync, readdirSync, statSync } from "node:fs";
import { dirname, join } from "node:path";
import { parseStatement, UnsupportedMarkdown, type MarkdownProblem } from "./markdown";

export const LOCALES = ["th", "en"] as const;
export type Locale = (typeof LOCALES)[number];

export const isLocale = (value: string): value is Locale =>
  LOCALES.some((locale) => locale === value);

export interface LocalizedText {
  th: string;
  en: string;
}

export type TaskStatus = "draft" | "verified" | "published" | "rejected";

export interface TaskRecord {
  id: string;
  version: number;
  status: TaskStatus;
  title: LocalizedText;
  topics: string[];
  difficulty: number;
  locales: Locale[];
  limits: { time_ms: number; memory_mb: number };
  checker: { kind: string; path?: string };
  origin: { kind: string; pipeline?: string; source?: string; license?: string };
  verification: { status: string; reference_solution: string; methods: string[] };
}

export interface TopicEntry {
  id: string;
  en: string;
  th: string;
}

export interface Bank {
  /** Absolute path of the `content/` directory this bank was read from. */
  root: string;
  topics: TopicEntry[];
  tasks: TaskRecord[];
}

export class BankError extends Error {
  constructor(message: string) {
    super(message);
    this.name = "BankError";
  }
}

export class TaskNotFound extends BankError {
  constructor(id: string, known: string[]) {
    super(`task "${id}" is not in the bank (${known.length} task(s): ${known.join(", ")})`);
    this.name = "TaskNotFound";
  }
}

export class StatementMissing extends BankError {
  constructor(taskId: string, locale: Locale) {
    super(`task "${taskId}" claims locale "${locale}" but content/tasks/${taskId}/statement.${locale}.md does not exist`);
    this.name = "StatementMissing";
  }
}

/** Walk up from the process directory: `bun test` runs from the repo root, `next build` from `web/`. */
export function defaultContentRoot(): string {
  let directory = process.cwd();
  for (let depth = 0; depth < 6; depth += 1) {
    const candidate = join(directory, "content");
    if (existsSync(join(candidate, "topics.json"))) return candidate;
    const parent = dirname(directory);
    if (parent === directory) break;
    directory = parent;
  }
  throw new BankError(`no content/topics.json above ${process.cwd()} — cannot read the bank`);
}

const readJson = (path: string): unknown => {
  try {
    return JSON.parse(readFileSync(path, "utf8")) as unknown;
  } catch (error) {
    throw new BankError(`${path}: unreadable JSON (${(error as Error).message})`);
  }
};

const record = (value: unknown, where: string): Record<string, unknown> => {
  if (typeof value !== "object" || value === null || Array.isArray(value)) {
    throw new BankError(`${where}: expected an object`);
  }
  return value as Record<string, unknown>;
};

const string = (value: unknown, where: string): string => {
  if (typeof value !== "string" || value.length === 0) throw new BankError(`${where}: expected a non-empty string`);
  return value;
};

const integer = (value: unknown, where: string): number => {
  if (typeof value !== "number" || !Number.isInteger(value)) throw new BankError(`${where}: expected an integer`);
  return value;
};

const stringList = (value: unknown, where: string): string[] => {
  if (!Array.isArray(value)) throw new BankError(`${where}: expected an array`);
  return value.map((item, index) => string(item, `${where}[${index}]`));
};

const localized = (value: unknown, where: string): LocalizedText => {
  const text = record(value, where);
  return { th: string(text.th, `${where}.th`), en: string(text.en, `${where}.en`) };
};

const TASK_STATUSES: readonly TaskStatus[] = ["draft", "verified", "published", "rejected"];

const taskStatus = (value: unknown, where: string): TaskStatus => {
  const status = string(value, where);
  const known = TASK_STATUSES.find((candidate) => candidate === status);
  if (!known) throw new BankError(`${where}: unknown status "${status}"`);
  return known;
};

const parseTask = (value: unknown, where: string): TaskRecord => {
  const task = record(value, where);
  const limits = record(task.limits, `${where}.limits`);
  const checker = record(task.checker, `${where}.checker`);
  const origin = record(task.origin, `${where}.origin`);
  const verification = record(task.verification, `${where}.verification`);
  const locales = stringList(task.locales, `${where}.locales`).map((locale) => {
    if (!isLocale(locale)) throw new BankError(`${where}.locales: "${locale}" is not a known locale`);
    return locale as Locale;
  });

  return {
    id: string(task.id, `${where}.id`),
    version: integer(task.version, `${where}.version`),
    status: taskStatus(task.status, `${where}.status`),
    title: localized(task.title, `${where}.title`),
    topics: stringList(task.topics, `${where}.topics`),
    difficulty: integer(task.difficulty, `${where}.difficulty`),
    locales,
    limits: {
      time_ms: integer(limits.time_ms, `${where}.limits.time_ms`),
      memory_mb: integer(limits.memory_mb, `${where}.limits.memory_mb`),
    },
    checker: {
      kind: string(checker.kind, `${where}.checker.kind`),
      ...(checker.path === undefined ? {} : { path: string(checker.path, `${where}.checker.path`) }),
    },
    origin: {
      kind: string(origin.kind, `${where}.origin.kind`),
      ...(origin.pipeline === undefined ? {} : { pipeline: string(origin.pipeline, `${where}.origin.pipeline`) }),
      ...(origin.source === undefined ? {} : { source: string(origin.source, `${where}.origin.source`) }),
      ...(origin.license === undefined ? {} : { license: string(origin.license, `${where}.origin.license`) }),
    },
    verification: {
      status: string(verification.status, `${where}.verification.status`),
      reference_solution: string(verification.reference_solution, `${where}.verification.reference_solution`),
      methods: stringList(verification.methods, `${where}.verification.methods`),
    },
  };
};

export function readBank(root: string = defaultContentRoot()): Bank {
  const topicsPath = join(root, "topics.json");
  const topicsDoc = record(readJson(topicsPath), topicsPath);
  if (!Array.isArray(topicsDoc.topics)) throw new BankError(`${topicsPath}: expected a topics array`);
  const topics = topicsDoc.topics.map((entry, index) => {
    const where = `${topicsPath}.topics[${index}]`;
    const topic = record(entry, where);
    return {
      id: string(topic.id, `${where}.id`),
      en: string(topic.en, `${where}.en`),
      th: string(topic.th, `${where}.th`),
    };
  });

  const tasksDir = join(root, "tasks");
  if (!existsSync(tasksDir)) throw new BankError(`${tasksDir}: the bank has no tasks directory`);
  const tasks = readdirSync(tasksDir)
    .sort()
    .filter((entry) => statSync(join(tasksDir, entry)).isDirectory())
    .map((entry) => {
      const taskPath = join(tasksDir, entry, "task.json");
      if (!existsSync(taskPath)) throw new BankError(`${join(tasksDir, entry)}: no task.json`);
      const task = parseTask(readJson(taskPath), taskPath);
      if (task.id !== entry) throw new BankError(`${taskPath}: id "${task.id}" does not match its directory "${entry}"`);
      return task;
    });

  return { root, topics, tasks };
}

export const findTask = (bank: Bank, id: string): TaskRecord => {
  const task = bank.tasks.find((candidate) => candidate.id === id);
  if (!task) throw new TaskNotFound(id, bank.tasks.map((candidate) => candidate.id));
  return task;
};

export const statementPath = (bank: Bank, taskId: string, locale: Locale): string =>
  join(bank.root, "tasks", taskId, `statement.${locale}.md`);

export function readStatement(bank: Bank, task: TaskRecord, locale: Locale): string {
  const path = statementPath(bank, task.id, locale);
  if (!task.locales.includes(locale) || !existsSync(path)) throw new StatementMissing(task.id, locale);
  return readFileSync(path, "utf8");
}

export interface Sample {
  index: number;
  input: string;
  output: string;
}

/** Samples are the task's own `examples/N.in` + `N.out`; a half pair is a broken task, not an empty list. */
export function readSamples(bank: Bank, task: TaskRecord): Sample[] {
  const directory = join(bank.root, "tasks", task.id, "examples");
  if (!existsSync(directory)) throw new BankError(`content/tasks/${task.id}/examples: missing — every task ships samples`);

  const samples = readdirSync(directory)
    .map((entry) => /^(\d+)\.in$/.exec(entry))
    .filter((match): match is RegExpExecArray => match !== null)
    .map((match) => {
      const stem = match[1] ?? "";
      const outputPath = join(directory, `${stem}.out`);
      if (!existsSync(outputPath)) {
        throw new BankError(`content/tasks/${task.id}/examples/${stem}.in has no ${stem}.out`);
      }
      return {
        index: Number(stem),
        input: readFileSync(join(directory, `${stem}.in`), "utf8").replace(/\r\n/g, "\n"),
        output: readFileSync(outputPath, "utf8").replace(/\r\n/g, "\n"),
      };
    })
    .sort((left, right) => left.index - right.index);

  if (samples.length === 0) throw new BankError(`content/tasks/${task.id}/examples: no N.in samples`);
  return samples;
};

/** Servable is one predicate for the whole surface: published *and* machine-verified. */
export const isServable = (task: TaskRecord): boolean =>
  task.status === "published" && task.verification.status === "verified";

export interface TaskView {
  id: string;
  locale: Locale;
  title: string;
  status: TaskStatus;
  servable: boolean;
  difficulty: number;
  limits: { timeMs: number; memoryMb: number };
  checker: { kind: string; path?: string };
  origin: { kind: string; pipeline?: string; source?: string; license?: string };
  topics: { id: string; label: string }[];
  samples: Sample[];
  statementHtml: string;
  /** Every locale this task can be read in — the switch renders these, never a guess. */
  locales: Locale[];
}

/**
 * The page model. One function serves both screens and the gate sweep, so "what the task view shows"
 * cannot drift between the page, the test and the bank check.
 */
export function taskView(bank: Bank, id: string, locale: Locale): TaskView {
  const task = findTask(bank, id);
  const source = readStatement(bank, task, locale);
  const { html, problems } = parseStatement(source);
  if (problems.length > 0) {
    throw new UnsupportedMarkdown(`content/tasks/${task.id}/statement.${locale}.md`, problems);
  }

  const topics = task.topics.map((topicId) => {
    const topic = bank.topics.find((candidate) => candidate.id === topicId);
    if (!topic) throw new BankError(`content/tasks/${task.id}/task.json: unknown topic "${topicId}"`);
    return { id: topic.id, label: topic[locale] };
  });

  return {
    id: task.id,
    locale,
    title: task.title[locale],
    status: task.status,
    servable: isServable(task),
    difficulty: task.difficulty,
    limits: { timeMs: task.limits.time_ms, memoryMb: task.limits.memory_mb },
    checker: task.checker,
    origin: task.origin,
    topics,
    samples: readSamples(bank, task),
    statementHtml: html,
    locales: task.locales,
  };
}

export type { MarkdownProblem };
