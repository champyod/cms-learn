// The gate's own reader: build every task page for every locale it claims, and prove the rendering
// accounts for every word of the statement.
//
// `next build` proves the pages compile; this proves they are right. The two things it asserts are the
// two that fail silently: a page built from a task whose facts are missing (a blank column reads as
// "no limit"), and a renderer that drops a construct instead of refusing it.
//
// Usage: bun web/src/lib/gate-sweep.ts [content-root]
import { readFileSync } from "node:fs";

import { LOCALES, readBank, statementPath, taskView, type Locale } from "./bank";
import { htmlText, statementText } from "./markdown";

const root = process.argv[2];
const bank = readBank(root);

const failures: string[] = [];
const perLocale = new Map<Locale, number>();
const seenTopics = new Set<string>();
let samples = 0;

for (const task of bank.tasks) {
  for (const locale of LOCALES) {
    if (!task.locales.includes(locale)) continue;

    let view;
    try {
      view = taskView(bank, task.id, locale);
    } catch (error) {
      failures.push(`${task.id}/${locale}: ${(error as Error).message}`);
      continue;
    }

    if (view.title.trim().length === 0) failures.push(`${task.id}/${locale}: empty title`);
    if (view.statementHtml.trim().length === 0) failures.push(`${task.id}/${locale}: empty statement`);
    if (view.samples.length === 0) failures.push(`${task.id}/${locale}: no samples`);
    if (view.topics.length === 0) failures.push(`${task.id}/${locale}: no topics`);
    if (view.limits.timeMs <= 0 || view.limits.memoryMb <= 0) failures.push(`${task.id}/${locale}: non-positive limit`);

    // The property: strip the subset's syntax from the source, strip the tags from the output, and the
    // two must be the same words. A dropped list item or a swallowed paragraph shows up here.
    const source = readFileSync(statementPath(bank, task.id, locale), "utf8");
    const fromSource = statementText(source);
    const fromHtml = htmlText(view.statementHtml);
    if (fromSource !== fromHtml) {
      failures.push(
        `${task.id}/${locale}: rendering lost or invented text\n    source: ${fromSource.slice(0, 160)}\n    html:   ${fromHtml.slice(0, 160)}`,
      );
    }

    perLocale.set(locale, (perLocale.get(locale) ?? 0) + 1);
    samples += view.samples.length;
    for (const topic of view.topics) seenTopics.add(topic.id);
  }
}

const pages = [...perLocale.values()].reduce((total, count) => total + count, 0);
const summary =
  `web sweep — tasks ${bank.tasks.length} · locales ${[...perLocale.keys()].sort().join("+")} · ` +
  `pages ${pages} · samples ${samples} · topics ${seenTopics.size}`;

if (failures.length > 0) {
  console.error(`web sweep — ${failures.length} failure(s) · ${summary}`);
  for (const failure of failures) console.error(`  ✗ ${failure}`);
  process.exit(1);
}

// An empty bank is a sweep over nothing, which is not a pass.
if (pages === 0) {
  console.error(`web sweep — nothing to sweep (${summary})`);
  process.exit(1);
}

console.log(`${summary} — OK`);
