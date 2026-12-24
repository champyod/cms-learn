export type TokenKind = "keyword" | "typeName" | "string" | "comment" | "number" | "meta";

export interface TokenSpan {
  from: number;
  to: number;
  kind: TokenKind;
}

export interface ScanState {
  inBlockComment: boolean;
}

interface LanguageSpec {
  lineComment: string;
  hasBlockComment: boolean;
  hasPreprocessor: boolean;
  hasTripleQuotes: boolean;
  keywords: ReadonlySet<string>;
  types: ReadonlySet<string>;
}

const setOf = (words: string): ReadonlySet<string> => new Set(words.split(/\s+/).filter(Boolean));

const CPP: LanguageSpec = {
  lineComment: "//",
  hasBlockComment: true,
  hasPreprocessor: true,
  hasTripleQuotes: false,
  keywords: setOf(
    "alignas alignof auto break case catch class concept const consteval constexpr constinit const_cast continue co_await co_return co_yield decltype default delete do dynamic_cast else enum explicit export extern false for friend goto if inline mutable namespace new noexcept nullptr operator override private protected public register reinterpret_cast requires return sizeof static static_assert static_cast struct switch template this throw true try typedef typeid typename union using virtual volatile while",
  ),
  types: setOf(
    "bool char char8_t char16_t char32_t double float int long short signed unsigned void wchar_t size_t int64_t uint64_t int32_t uint32_t string vector",
  ),
};

const PYTHON: LanguageSpec = {
  lineComment: "#",
  hasBlockComment: false,
  hasPreprocessor: false,
  hasTripleQuotes: true,
  keywords: setOf(
    "and as assert async await break class continue def del elif else except finally for from global if import in is lambda match case nonlocal not or pass raise return try while with yield True False None",
  ),
  types: setOf("int float str bool list dict set tuple bytes object"),
};

const JAVA: LanguageSpec = {
  lineComment: "//",
  hasBlockComment: true,
  hasPreprocessor: false,
  hasTripleQuotes: false,
  keywords: setOf(
    "abstract assert break case catch class const continue default do else enum extends final finally for goto if implements import instanceof interface native new package private protected public return static strictfp super switch synchronized this throw throws transient try var while true false null record sealed permits yield",
  ),
  types: setOf("boolean byte char double float int long short void String List Map Set"),
};

const RUST: LanguageSpec = {
  lineComment: "//",
  hasBlockComment: true,
  hasPreprocessor: false,
  hasTripleQuotes: false,
  keywords: setOf(
    "as async await break const continue crate dyn else enum extern false fn for if impl in let loop match mod move mut pub ref return self Self static struct super trait true type unsafe use where while",
  ),
  types: setOf(
    "bool char f32 f64 i8 i16 i32 i64 i128 isize str u8 u16 u32 u64 u128 usize String Vec Option Result",
  ),
};

const SPECS: Record<string, LanguageSpec> = {
  cpp: CPP,
  c: CPP,
  python: PYTHON,
  java: JAVA,
  rust: RUST,
};

function specFor(language: string): LanguageSpec | null {
  return SPECS[language] ?? null;
}

function isIdentifierStart(character: string): boolean {
  return /[A-Za-z_]/.test(character);
}

function isIdentifierPart(character: string): boolean {
  return /[A-Za-z0-9_]/.test(character);
}

export function tokenizeLine(line: string, language: string, state: ScanState): TokenSpan[] {
  const spec = specFor(language);
  if (spec === null) return [];
  const spans: TokenSpan[] = [];
  let index = 0;
  if (state.inBlockComment) {
    const close = line.indexOf("*/");
    if (close === -1) {
      if (line.length > 0) spans.push({ from: 0, to: line.length, kind: "comment" });
      return spans;
    }
    spans.push({ from: 0, to: close + 2, kind: "comment" });
    state.inBlockComment = false;
    index = close + 2;
  }
  while (index < line.length) {
    const character = line[index];
    if (character === " " || character === "\t") {
      index += 1;
      continue;
    }
    if (spec.hasBlockComment && line.startsWith("/*", index)) {
      const close = line.indexOf("*/", index + 2);
      if (close === -1) {
        spans.push({ from: index, to: line.length, kind: "comment" });
        state.inBlockComment = true;
        break;
      }
      spans.push({ from: index, to: close + 2, kind: "comment" });
      index = close + 2;
      continue;
    }
    if (line.startsWith(spec.lineComment, index)) {
      spans.push({ from: index, to: line.length, kind: "comment" });
      break;
    }
    if (spec.hasPreprocessor && index === 0 && character === "#") {
      spans.push({ from: 0, to: line.length, kind: "meta" });
      break;
    }
    if (spec.hasTripleQuotes && (line.startsWith('"""', index) || line.startsWith("'''", index))) {
      spans.push({ from: index, to: line.length, kind: "string" });
      break;
    }
    if (character === '"' || character === "'" || character === "`") {
      const quote = character;
      let cursor = index + 1;
      while (cursor < line.length) {
        const next = line[cursor];
        if (next === "\\") {
          cursor += 2;
          continue;
        }
        cursor += 1;
        if (next === quote) break;
      }
      spans.push({ from: index, to: Math.min(cursor, line.length), kind: "string" });
      index = Math.min(cursor, line.length);
      continue;
    }
    if (/[0-9]/.test(character)) {
      const match = /^(0[xX][0-9a-fA-F]+|\d+(\.\d+)?([eE][+-]?\d+)?)/.exec(line.slice(index));
      const length = match === null ? 1 : match[0].length;
      spans.push({ from: index, to: index + length, kind: "number" });
      index += length;
      continue;
    }
    if (isIdentifierStart(character)) {
      let cursor = index + 1;
      while (cursor < line.length && isIdentifierPart(line[cursor])) cursor += 1;
      const word = line.slice(index, cursor);
      if (spec.keywords.has(word)) {
        spans.push({ from: index, to: cursor, kind: "keyword" });
      } else if (spec.types.has(word)) {
        spans.push({ from: index, to: cursor, kind: "typeName" });
      }
      index = cursor;
      continue;
    }
    index += 1;
  }
  return spans;
}
