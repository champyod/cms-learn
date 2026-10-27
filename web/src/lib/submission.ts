// What a submission screen may do today, and what it must refuse.
//
// Nothing grades source code yet: step 003.4 (the `isolate` judge) waits on its host and the `api`
// service does not exist, so there is no endpoint to post to and no verdict to show. Repo AGENTS.md
// forbids inventing an endpoint, and invariant 6 forbids a fallback a student would read as real
// material — so this module is the whole submission contract for now: it validates what a student
// entered (which is real, testable work) and it refuses to accept anything, naming the reason.
//
// The refusal is a value, not an exception, so the screen has one place to render it from and a test
// can assert every refusal without a browser.
import { fill, type Copy } from "./i18n";

export const MAX_SOURCE_BYTES = 64 * 1024;

export const LANGUAGES = ["cpp", "rust", "python"] as const;
export type Language = (typeof LANGUAGES)[number];

/** One extension per language: the judge will compile by extension, so the UI accepts the same set. */
export const LANGUAGE_EXTENSIONS: Record<Language, string> = {
  cpp: ".cpp",
  rust: ".rs",
  python: ".py",
};

export const languageForFilename = (filename: string): Language | null => {
  const lower = filename.toLowerCase();
  const match = LANGUAGES.find((language) => lower.endsWith(LANGUAGE_EXTENSIONS[language]));
  return match ?? null;
};

export type SourceRefusal = "empty" | "too-large" | "bad-extension" | "language-mismatch";
export type SubmitRefusal = "judge-not-built" | "unverified-task";

export interface SourceInput {
  language: Language;
  source: string;
  /** Present when the student uploaded a file rather than typing. */
  filename?: string;
}

const byteLength = (text: string): number => new TextEncoder().encode(text).length;

export function checkSource(input: SourceInput): { ok: true } | { ok: false; refusal: SourceRefusal } {
  if (input.filename !== undefined) {
    const fromFilename = languageForFilename(input.filename);
    if (fromFilename === null) return { ok: false, refusal: "bad-extension" };
    if (fromFilename !== input.language) return { ok: false, refusal: "language-mismatch" };
  }
  if (input.source.trim().length === 0) return { ok: false, refusal: "empty" };
  if (byteLength(input.source) > MAX_SOURCE_BYTES) return { ok: false, refusal: "too-large" };
  return { ok: true };
}

/**
 * The one submit path. It has no success case yet, on purpose: a screen that reported "queued" with
 * nothing behind it would be a fabricated verdict, and one that reported a result would be worse.
 */
export function submitSource(
  input: SourceInput,
  servable: boolean,
): { ok: false; refusal: SourceRefusal | SubmitRefusal } {
  const checked = checkSource(input);
  if (!checked.ok) return checked;
  return { ok: false, refusal: servable ? "judge-not-built" : "unverified-task" };
}

export const refusalMessage = (refusal: SourceRefusal | SubmitRefusal, dictionary: Copy): string => {
  switch (refusal) {
    case "empty":
      return dictionary.refusalEmpty;
    case "too-large":
      return fill(dictionary.refusalTooLarge, { kb: MAX_SOURCE_BYTES / 1024 });
    case "bad-extension":
      return dictionary.refusalBadExtension;
    case "language-mismatch":
      return dictionary.refusalLanguageMismatch;
    case "judge-not-built":
      return dictionary.noticeJudge;
    case "unverified-task":
      return dictionary.noticeUnverified;
  }
};
