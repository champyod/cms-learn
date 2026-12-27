export type LanguageFamily = "cpp" | "python" | "java" | "rust";

// Matches the 10 canonical language ids emitted by deploy/nsjail/languages.json
// and proto/cms/v1/bank.proto, plus legacy aliases accepted by bank.
export const CANONICAL_LANGUAGE_TOKENS = [
  "c17",
  "cpp11",
  "cpp14",
  "cpp17",
  "cpp20",
  "cpp23",
  "python3_cpython",
  "python3_pypy",
  "java_lts",
  "rust",
] as const;

export type CanonicalLanguageToken = (typeof CANONICAL_LANGUAGE_TOKENS)[number];

const TOKEN_TO_FAMILY: Readonly<Record<string, LanguageFamily>> = {
  c17: "cpp",
  cpp11: "cpp",
  cpp14: "cpp",
  cpp17: "cpp",
  cpp20: "cpp",
  cpp23: "cpp",
  python3_cpython: "python",
  python3_pypy: "python",
  java_lts: "java",
  rust: "rust",
  c: "cpp",
  cpp: "cpp",
  "c++": "cpp",
  python: "python",
  python3: "python",
  java: "java",
};

export function resolveLanguageFamily(language: string): LanguageFamily | null {
  const normalized = language.trim().toLowerCase();
  if (normalized === "") {
    return null;
  }
  return TOKEN_TO_FAMILY[normalized] ?? null;
}
