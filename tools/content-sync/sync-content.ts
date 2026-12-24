import { createHash } from "node:crypto";
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { join, resolve } from "node:path";

interface TopicJson {
  id: string;
  en: string;
  th: string;
}

interface StageJson {
  id: string;
  title: { en: string; th: string };
  difficulty: { min: number; max: number };
  tags: string[];
}

interface TrackJson {
  id: string;
  title: { en: string; th: string };
  stages: StageJson[];
}

interface TaskJson {
  id: string;
  version: number;
  status: string;
  title: { en: string; th: string };
  topics: string[];
  difficulty: number;
  locales: string[];
  limits: {
    time_ms: number;
    memory_used_mb: number;
    memory_reserved_mb: number;
  };
  checker: { kind: string; path?: string };
  origin: { kind: string };
  kind?: string;
  points?: number;
  allowed_languages?: string[];
  subtasks?: unknown[];
}

const SLUG_RE = /^[a-z0-9][a-z0-9-]{1,63}$/;
const TASK_ID_RE = /^[a-z0-9-]+$/;
const VALID_ORIGINS = new Set(["original", "imported", "ai"]);
const VALID_KINDS = new Set(["batch", "interactive", "grader_linked", "output_only"]);
const VALID_CHECKERS = new Set(["standard", "token", "testlib", "interactive"]);
const VALID_STATUSES = new Set(["draft", "certified", "published", "rejected"]);

function sha256Hex(input: string): string {
  return createHash("sha256").update(input, "utf8").digest("hex");
}

function escapeHtml(text: string): string {
  return text
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;");
}

function renderLatexInline(latex: string, display: boolean): string {
  const mode = display ? "block" : "inline";
  const body = latex
    .replaceAll("\\le", "\u2264")
    .replaceAll("\\ge", "\u2265")
    .replaceAll("\\ne", "\u2260")
    .replaceAll("\\times", "\u00D7")
    .replaceAll("\\cdot", "\u22C5")
    .replaceAll("\\infty", "\u221E")
    .replaceAll("\\sum", "\u2211");
  return `<math display="${mode}"><mrow><mtext>${escapeHtml(body)}</mtext></mrow></math>`;
}

function sanitizeMarkdownStatement(markdown: string): string {
  let text = markdown;
  text = text.replace(/<\s*(script|style|iframe|object|embed|svg|form)\b[\s\S]*?<\s*\/\s*\1\s*>/gi, "");
  text = text.replace(/<\s*(input|script|style|iframe|object|embed|svg|form)\b[^>]*>/gi, "");
  text = text.replace(/\s+on[a-z]+\s*=\s*(?:"[^"]*"|'[^']*'|[^\s>]+)/gi, "");
  text = text.replace(/\s+style\s*=\s*(?:"[^"]*"|'[^']*'|[^\s>]+)/gi, "");
  text = text.replace(/(href\s*=\s*["']?)\s*(?:javascript|data|vbscript):[^"'\s>]*/gi, "$1#");

  const blocks = text.split(/\r?\n\r?\n/);
  const htmlBlocks: string[] = [];
  for (const block of blocks) {
    const trimmed = block.trim();
    if (!trimmed) {
      continue;
    }
    if (trimmed.startsWith("```")) {
      const lines = trimmed.split(/\r?\n/);
      const code = lines.slice(1, lines.at(-1)?.startsWith("```") ? -1 : undefined).join("\n");
      htmlBlocks.push(`<pre><code>${escapeHtml(code)}</code></pre>`);
      continue;
    }
    const withMath = trimmed
      .replace(/\$\$([\s\S]+?)\$\$/g, (_, expr: string) => renderLatexInline(expr, true))
      .replace(/\$([^$\n]+?)\$/g, (_, expr: string) => renderLatexInline(expr, false));
    htmlBlocks.push(`<p>${withMath}</p>`);
  }
  return htmlBlocks.join("\n");
}

function decodeEntities(text: string): string {
  return text
    .replace(/&#x([0-9a-f]+);?/gi, (_, hex: string) => String.fromCodePoint(parseInt(hex, 16)))
    .replace(/&#([0-9]+);?/g, (_, dec: string) => String.fromCodePoint(parseInt(dec, 10)))
    .replace(/&colon;/gi, ":")
    .replace(/&tab;/gi, "\t")
    .replace(/&newline;/gi, "\n")
    .replace(/&amp;/gi, "&");
}

function assertCleanHtml(html: string, label: string, errors: string[]): void {
  const decoded = decodeEntities(html);
  if (/<\s*script\b/i.test(decoded)) {
    errors.push(`${label}: sanitized output contains <script>`);
  }
  if (/<\s*style\b/i.test(decoded) || /\bstyle\s*=/i.test(decoded)) {
    errors.push(`${label}: sanitized output contains inline style or <style>`);
  }
  if (/\bon[a-z]+\s*=/i.test(decoded)) {
    errors.push(`${label}: sanitized output contains event handler attribute`);
  }
  if (/(?:javascript|data|vbscript)\s*:/i.test(decoded)) {
    errors.push(`${label}: sanitized output contains forbidden URL scheme`);
  }
}

function main(): void {
  const args = process.argv.slice(2);
  const checkOnly = args.includes("--check");
  const repoRoot = resolve(import.meta.dir, "..", "..");
  const contentRoot = join(repoRoot, "content");
  const errors: string[] = [];

  const topicsDoc = JSON.parse(readFileSync(join(contentRoot, "topics.json"), "utf8")) as {
    topics: TopicJson[];
  };
  const topicIds = new Set<string>();
  for (const topic of topicsDoc.topics) {
    if (!SLUG_RE.test(topic.id)) {
      errors.push(`topic ${topic.id}: fails topics_id_shape`);
    }
    if (!topic.en.trim() || !topic.th.trim()) {
      errors.push(`topic ${topic.id}: empty en or th label`);
    }
    topicIds.add(topic.id);
  }

  const tracksDoc = JSON.parse(readFileSync(join(contentRoot, "tracks.json"), "utf8")) as {
    tracks: TrackJson[];
  };
  let stageCount = 0;
  for (const track of tracksDoc.tracks) {
    if (!SLUG_RE.test(track.id)) {
      errors.push(`track ${track.id}: fails tracks_id_shape`);
    }
    for (const stage of track.stages) {
      stageCount += 1;
      if (stage.tags.length === 0) {
        errors.push(`stage ${stage.id}: empty topic_ids`);
      }
      for (const tag of stage.tags) {
        if (!topicIds.has(tag)) {
          errors.push(`stage ${stage.id}: unknown topic ${tag}`);
        }
      }
      if (
        stage.difficulty.min < 800 ||
        stage.difficulty.max > 3500 ||
        stage.difficulty.min > stage.difficulty.max
      ) {
        errors.push(`stage ${stage.id}: invalid difficulty band`);
      }
    }
  }

  const tasksDir = join(contentRoot, "tasks");
  const taskDirs = readdirSync(tasksDir, { withFileTypes: true })
    .filter((entry) => entry.isDirectory())
    .map((entry) => entry.name)
    .sort();

  const records: Array<{ task_id: string; task_version: number; content_hash_sha256: string }> = [];

  for (const slug of taskDirs) {
    const dir = join(tasksDir, slug);
    const taskPath = join(dir, "task.json");
    if (!existsSync(taskPath)) {
      errors.push(`task ${slug}: missing task.json`);
      continue;
    }
    const rawTaskJson = readFileSync(taskPath, "utf8");
    const task = JSON.parse(rawTaskJson) as TaskJson;

    if (!TASK_ID_RE.test(task.id)) {
      errors.push(`task ${slug}: invalid task_id ${task.id}`);
    }
    if (!Number.isInteger(task.version) || task.version <= 0) {
      errors.push(`task ${slug}: task_version must be > 0`);
    }
    if (!VALID_STATUSES.has(task.status)) {
      errors.push(`task ${slug}: invalid status ${task.status}`);
    }
    if (!VALID_ORIGINS.has(task.origin.kind)) {
      errors.push(`task ${slug}: invalid origin ${task.origin.kind}`);
    }
    const taskKind = task.kind ?? "batch";
    if (!VALID_KINDS.has(taskKind)) {
      errors.push(`task ${slug}: invalid task_kind ${taskKind}`);
    }
    if (!VALID_CHECKERS.has(task.checker.kind)) {
      errors.push(`task ${slug}: invalid checker_kind ${task.checker.kind}`);
    }
    if (task.difficulty < 800 || task.difficulty > 3500 || task.difficulty % 100 !== 0) {
      errors.push(`task ${slug}: difficulty ${task.difficulty} violates 800..3500 step 100`);
    }
    if (task.limits.time_ms < 100 || task.limits.time_ms > 20000) {
      errors.push(`task ${slug}: time_limit_ms out of 100..20000`);
    }
    if (
      task.limits.memory_used_mb < 16 ||
      task.limits.memory_used_mb > 1024 ||
      task.limits.memory_reserved_mb < 16 ||
      task.limits.memory_reserved_mb > 1024 ||
      task.limits.memory_used_mb > task.limits.memory_reserved_mb
    ) {
      errors.push(`task ${slug}: memory limits violate 16..1024 used <= reserved`);
    }
    const points = task.points ?? 100;
    if (!Number.isInteger(points) || points < 1 || points > 1000) {
      errors.push(`task ${slug}: points out of 1..1000`);
    }
    if (task.topics.length === 0) {
      errors.push(`task ${slug}: topic_ids must be non-empty`);
    }
    for (const topicId of task.topics) {
      if (!topicIds.has(topicId)) {
        errors.push(`task ${slug}: unknown topic ${topicId}`);
      }
    }
    const enPath = join(dir, "statement.en.md");
    const thPath = join(dir, "statement.th.md");
    const enMd = existsSync(enPath) ? readFileSync(enPath, "utf8") : "";
    const thMd = existsSync(thPath) ? readFileSync(thPath, "utf8") : "";
    if (!enMd.trim()) {
      errors.push(`task ${slug}: missing or empty statement.en.md`);
    }
    if (!thMd.trim()) {
      errors.push(`task ${slug}: missing or empty statement.th.md`);
    }

    const enHtml = sanitizeMarkdownStatement(enMd);
    const thHtml = sanitizeMarkdownStatement(thMd);
    assertCleanHtml(enHtml, `${slug}.statement_en_html`, errors);
    assertCleanHtml(thHtml, `${slug}.statement_th_html`, errors);

    const hashInput = JSON.stringify({
      task_id: task.id,
      task_version: task.version,
      title: task.title,
      difficulty: task.difficulty,
      topics: [...task.topics].sort(),
      limits: task.limits,
      checker: task.checker.kind,
      origin: task.origin.kind,
      kind: taskKind,
      points,
      statement_en_sha256: sha256Hex(enMd),
      statement_th_sha256: sha256Hex(thMd),
    });
    const contentHash = sha256Hex(hashInput);
    if (!/^[0-9a-f]{64}$/.test(contentHash)) {
      errors.push(`task ${slug}: content_hash_sha256 is not 64 lowercase hex`);
    }
    records.push({
      task_id: task.id,
      task_version: task.version,
      content_hash_sha256: contentHash,
    });
  }

  if (errors.length > 0) {
    for (const err of errors) {
      console.error(`content-sync ERROR: ${err}`);
    }
    process.exit(1);
  }

  if (checkOnly) {
    console.log(
      `content-sync OK: ${topicIds.size} topics, ${tracksDoc.tracks.length} tracks (${stageCount} stages), ${records.length} tasks validated`,
    );
    for (const rec of records) {
      console.log(`  ${rec.task_id}@v${rec.task_version} sha256=${rec.content_hash_sha256}`);
    }
    return;
  }

  console.log(JSON.stringify({ topics: topicIds.size, tracks: tracksDoc.tracks.length, stages: stageCount, tasks: records }, null, 2));
}

main();
