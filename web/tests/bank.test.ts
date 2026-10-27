import { describe, expect, test } from "bun:test";
import { cpSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  BankError,
  LOCALES,
  StatementMissing,
  TaskNotFound,
  isServable,
  readBank,
  readSamples,
  taskView,
} from "../src/lib/bank";
import { htmlText, statementText } from "../src/lib/markdown";

const fixtureRoot = join(import.meta.dir, "fixtures/content");
const realRoot = join(import.meta.dir, "../../content");

/** A throwaway copy of the fixture bank, so a broken-bank case never touches the working tree. */
const withFixture = (mutate: (root: string) => void, assertion: (root: string) => void): void => {
  const work = mkdtempSync(join(tmpdir(), "cms-learn-bank-"));
  try {
    cpSync(fixtureRoot, work, { recursive: true });
    mutate(work);
    assertion(work);
  } finally {
    rmSync(work, { recursive: true, force: true });
  }
};

describe("bank reader", () => {
  test("reads the fixture bank", () => {
    const bank = readBank(fixtureRoot);
    expect(bank.tasks).toHaveLength(1);
    expect(bank.topics).toHaveLength(2);
    const task = bank.tasks[0];
    if (!task) throw new Error("fixture bank has no task");
    expect(task.id).toBe("fixture-task");
    expect(task.limits.time_ms).toBe(1000);
    expect(isServable(task)).toBe(false);
  });

  test("builds a page model for every locale the task claims", () => {
    const bank = readBank(fixtureRoot);
    for (const locale of LOCALES) {
      const view = taskView(bank, "fixture-task", locale);
      expect(view.title.length).toBeGreaterThan(0);
      expect(view.statementHtml.length).toBeGreaterThan(0);
      expect(view.topics).toHaveLength(2);
      expect(view.topics[0]?.label).toBe(locale === "th" ? "หัวข้อตัวอย่าง" : "Fixture topic");
      expect(view.samples).toHaveLength(1);
      expect(view.limits).toEqual({ timeMs: 1000, memoryMb: 256 });
    }
  });

  test("renders every word of the statement, at page-model level", () => {
    const bank = readBank(fixtureRoot);
    for (const locale of LOCALES) {
      const view = taskView(bank, "fixture-task", locale);
      const source = readFileSync(join(fixtureRoot, "tasks/fixture-task", `statement.${locale}.md`), "utf8");
      expect(htmlText(view.statementHtml)).toBe(statementText(source));
    }
  });

  test("an unknown task is a TaskNotFound, not an empty page", () => {
    expect(() => taskView(readBank(fixtureRoot), "no-such-task", "en")).toThrow(TaskNotFound);
  });

  test("a locale the task does not claim is a StatementMissing", () => {
    withFixture(
      (root) => {
        const path = join(root, "tasks/fixture-task/task.json");
        const task = JSON.parse(readFileSync(path, "utf8")) as { locales: string[] };
        task.locales = ["en"];
        writeFileSync(path, JSON.stringify(task, null, 2));
      },
      (root) => {
        expect(() => taskView(readBank(root), "fixture-task", "th")).toThrow(StatementMissing);
      },
    );
  });

  test("a statement file the task claims but does not ship is a StatementMissing", () => {
    withFixture(
      (root) => rmSync(join(root, "tasks/fixture-task/statement.th.md")),
      (root) => {
        expect(() => taskView(readBank(root), "fixture-task", "th")).toThrow(StatementMissing);
      },
    );
  });

  test("an example without its .out is a broken task", () => {
    withFixture(
      (root) => rmSync(join(root, "tasks/fixture-task/examples/1.out")),
      (root) => {
        const bank = readBank(root);
        const task = bank.tasks[0];
        if (!task) throw new Error("fixture bank has no task");
        expect(() => readSamples(bank, task)).toThrow(BankError);
      },
    );
  });

  test("a task.json missing a rendered field fails loudly", () => {
    withFixture(
      (root) => {
        const path = join(root, "tasks/fixture-task/task.json");
        const task = JSON.parse(readFileSync(path, "utf8")) as Record<string, unknown>;
        delete task.limits;
        writeFileSync(path, JSON.stringify(task, null, 2));
      },
      (root) => {
        expect(() => readBank(root)).toThrow(BankError);
      },
    );
  });

  test("the real bank builds for every task and locale", () => {
    const bank = readBank(realRoot);
    expect(bank.tasks.length).toBeGreaterThan(0);
    for (const task of bank.tasks) {
      for (const locale of task.locales) {
        const view = taskView(bank, task.id, locale);
        expect(view.title.length).toBeGreaterThan(0);
        expect(view.samples.length).toBeGreaterThan(0);
        expect(view.statementHtml.length).toBeGreaterThan(0);
      }
    }
  });
});
