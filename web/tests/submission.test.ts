import { describe, expect, test } from "bun:test";
import {
  LANGUAGE_EXTENSIONS,
  MAX_SOURCE_BYTES,
  checkSource,
  languageForFilename,
  refusalMessage,
  submitSource,
} from "../src/lib/submission";
import { copy } from "../src/lib/i18n";

describe("submission screen contract", () => {
  test("maps the three accepted extensions and refuses the rest", () => {
    expect(languageForFilename("main.cpp")).toBe("cpp");
    expect(languageForFilename("MAIN.RS")).toBe("rust");
    expect(languageForFilename("solution.py")).toBe("python");
    for (const rejected of ["main.c", "main.js", "main", "main.cpp.exe", "notes.txt"]) {
      expect(languageForFilename(rejected)).toBeNull();
    }
  });

  test("the accepted extensions are the ones the dictionary advertises", () => {
    expect(Object.values(LANGUAGE_EXTENSIONS)).toEqual([".cpp", ".rs", ".py"]);
  });

  test("refuses empty source", () => {
    expect(checkSource({ language: "cpp", source: "   \n\t\n" })).toEqual({ ok: false, refusal: "empty" });
  });

  test("refuses source over the byte limit even when the character count is under it", () => {
    const underLimit = "a".repeat(MAX_SOURCE_BYTES);
    expect(checkSource({ language: "cpp", source: underLimit }).ok).toBe(true);
    const multiByte = "ก".repeat(MAX_SOURCE_BYTES / 3 + 1); // 3 bytes per Thai codepoint
    expect(checkSource({ language: "cpp", source: multiByte })).toEqual({ ok: false, refusal: "too-large" });
  });

  test("refuses an upload whose extension does not match the selected language", () => {
    expect(checkSource({ language: "cpp", source: "int main(){}", filename: "main.py" })).toEqual({
      ok: false,
      refusal: "language-mismatch",
    });
    expect(checkSource({ language: "python", source: "print(1)", filename: "main.py" }).ok).toBe(true);
  });

  test("nothing is accepted today: the two refusals are the judge and an unverified task", () => {
    expect(submitSource({ language: "cpp", source: "int main(){}" }, false)).toEqual({
      ok: false,
      refusal: "unverified-task",
    });
    expect(submitSource({ language: "cpp", source: "int main(){}" }, true)).toEqual({
      ok: false,
      refusal: "judge-not-built",
    });
  });

  test("a validation refusal wins over the judge refusal, and is named", () => {
    expect(submitSource({ language: "cpp", source: "" }, true)).toEqual({ ok: false, refusal: "empty" });
  });

  test("every refusal renders words in both locales", () => {
    for (const locale of ["th", "en"] as const) {
      const dictionary = copy(locale);
      for (const refusal of [
        "empty",
        "too-large",
        "bad-extension",
        "language-mismatch",
        "judge-not-built",
        "unverified-task",
      ] as const) {
        expect(refusalMessage(refusal, dictionary).length).toBeGreaterThan(0);
      }
    }
  });
});
