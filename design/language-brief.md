# Language, before the switch is built

The product is English-first with Thai as its first additional language, and it must
never be designed for exactly two. This note records what the repository already
allows, what a third language would cost today, and the rule the interface must hold.

## What the content model already does

`content/schema/task.schema.json:73` declares `locales` as an array of free strings
with `minItems: 1`, no `enum` and no maximum. Nothing in the schema names a language,
so the model already carries any number of them, and neither English nor Thai is
privileged by it.

## What still assumes two

Every label in the content files is written as a pair of keys:

| File | Shape | Cost of a third language |
|---|---|---|
| `content/topics.json:5` | `{ "id": "io", "en": "Input / output", "th": "การรับส่งข้อมูล" }` | one more key per topic |
| `content/tracks.json` | `"title": { "en": …, "th": … }` | one more key per track, stage and module |

That is a mechanical addition per entry, not a redesign — but it is the thing that
makes "two languages" feel structural when it is only a pair of field names.

## The rule the interface holds

1. **English is the base.** It is the language every record must carry, the one the
   gate requires, and the fallback when another locale is missing.
2. **Thai is the first additional language, not a special case.** It is the acceptance
   test for the whole path — switch, address, fonts, line height, missing-translation
   rule — and it is added the same way a third language would be.
3. **The interface never counts languages.** No two-cell control, no "TH | EN" pair, no
   layout that assumes a fixed number. The switch lists the locales the data carries,
   in the order the locale list names, and a third or fourth locale adds rows to that
   list and nothing else.
4. **Widths are set by the longest label.** A control sized to `ไทย` breaks on
   `Deutsch` or `Suomi`. Every language control is sized to the longest name the locale
   list holds, not to the shortest.
5. **No language gets a custom layout**, because a custom layout for Thai becomes a
   layout the fourth language lacks: the Thai rules (no uppercase hierarchy, no
   synthesised italic, line height at least 1.45, a mono font that is never subset) are
   properties of text in general, and applying them everywhere is cheaper than
   special-casing them per locale.

## What this changes in the record

- The language switch is a **select in the header**, which scales to any count where a
  pair of cells cannot.
- The address model is asked next, and it must also be phrased for a list of locales
  rather than for two.
- The missing-translation rule that follows applies between the base and any
  additional language, not between English and Thai specifically.

## What is still open

- How the address carries the locale.
- What a page shows when one locale lacks a record.
- Which languages are actually supported at launch: Thai is first; the rest is a
  product decision, not a design one, and no other locale is named here.
