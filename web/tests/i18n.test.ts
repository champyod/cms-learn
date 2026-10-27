import { describe, expect, test } from "bun:test";
import { checkerLabel, copy, fill, originLabel, statusLabel } from "../src/lib/i18n";

/**
 * Keys whose value is the same in both languages on purpose: the brand, the language codes, the
 * language names a student picks from (a product name is not translated) and `testlib`, which is the
 * name of the library the checker is written in.
 */
const SHARED = new Set([
  "brand",
  "langTh",
  "langEn",
  "languageCpp",
  "languageRust",
  "languagePython",
  "checkerTestlib",
]);

const placeholders = (text: string): string[] =>
  [...text.matchAll(/\{(\w+)\}/g)].map((match) => match[1] ?? "").sort();

describe("copy", () => {
  test("every key is translated, not copied across", () => {
    const th = copy("th");
    const en = copy("en");
    const identical = Object.keys(th).filter(
      (key) => !SHARED.has(key) && th[key as keyof typeof th] === en[key as keyof typeof en],
    );
    expect(identical).toEqual([]);
  });

  test("both languages fill the same placeholders", () => {
    const th = copy("th");
    const en = copy("en");
    for (const key of Object.keys(th) as (keyof typeof th)[]) {
      expect(placeholders(th[key])).toEqual(placeholders(en[key]));
    }
  });

  test("fill substitutes every placeholder it is given, and leaves unknown ones alone", () => {
    expect(fill("sample {n} of {total}", { n: 2, total: 5 })).toBe("sample 2 of 5");
    expect(fill("up to {kb} KB", { other: 1 })).toBe("up to {kb} KB");
  });

  test("a dictionary state label exists for every task status", () => {
    const en = copy("en");
    for (const status of ["draft", "verified", "published", "rejected"] as const) {
      expect(statusLabel(status, en).length).toBeGreaterThan(0);
    }
    for (const origin of ["original", "imported", "ai"] as const) {
      expect(originLabel(origin, en).length).toBeGreaterThan(0);
    }
    for (const checker of ["standard", "token", "testlib", "interactive"] as const) {
      expect(checkerLabel(checker, en).length).toBeGreaterThan(0);
    }
  });
});
