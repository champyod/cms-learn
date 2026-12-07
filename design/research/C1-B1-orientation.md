# C1 · B1 — Orientation in the bank's table

## Inventory: what exists today

`api/templates/tasks.html` is the bank. Its list region, as built:

| Element | What it is | Handle |
|---|---|---|
| Page heading and lede | an `h1` and a one-line lede above everything | `api/templates/tasks.html` `<main>` |
| Level filter | a `fieldset` of rung radios *between* the heading and the table | same file, before the table |
| Table header | `thead` with `scope="col"` on both cells | `<thead>` |
| Columns | **Task, Difficulty** — two, not the four the record fixes | `<th scope="col">` ×2 |
| Striping | even rows tinted | `<tbody class="[&_tr:nth-child(even)]:bg-base-200">` |
| Sorting | none: no `aria-sort`, no sort links | 0 occurrences |
| Caption | none | 0 occurrences |

Two facts matter for orientation before any research:

1. **The record is ahead of the build.** Decision 41 fixes a four-column table and decision 69
   fixes those four facts; the shipped template carries two.
2. **Something else is already competing to orient the reader.** The level filter sits between
   the heading and the table, so the first thing above the first row is a control, not a
   statement of what the table holds.

## Sources (three independent, dated)

| Source | Claim | Date |
|---|---|---|
| GOV.UK Design System, Table | Use a `<caption>` to describe a table "in the same way you would use a heading"; `scope` tells assistive technology which cells are headers; "aim to have less data in your tables" | undated page, browsed 2026-12-07 |
| NN/g, Mobile Tables | "Locking headers and allowing users to select a subset of data" is what makes a large table usable on a small screen | published 2017-09-17, updated 2022-06-29 |
| Carbon Design System, Data table | The header row must match the row height; column titles are one or two words in sentence case; a sort arrow appears only on the sorted column | undated page, browsed 2026-12-07 |
| Deque, header cells | A table with no header markup or description leaves a non-sighted reader unable to tell what the table portrays | updated 2025-12-18 |

## Where they disagree

The three systems answer "what happens when the table is wider than the screen" differently,
and the disagreement is real rather than stylistic:

- **NN/g** — show a *subset* of columns, let the reader choose which, and lock the header.
- **GOV.UK** — reduce the data: split it across tables or pages, and shrink type rather than
  scroll sideways.
- **Carbon** — keep every column and change *density*; the header row follows the row height.

The record already follows NN/g on the header (sticky, decision 41) and Carbon on row height
(one scale for header and rows). It follows none of them yet on column priority, which is B2.

## What this settles for B1, and what it leaves

Settled by evidence, not by taste:

- The table needs an accessible name. A heading exists; nobody has connected it to the table.
- A table with more rows than the viewport needs a header that stays — recorded already.
- Three or four columns of short facts is inside what every source calls a *simple* table, so
  no `headers`/`id` machinery is warranted.

Left open for the operator: **what a reader is told, in words, above the first row.** The
heading names the page; the count states the filter's result; the caption names the table to
assistive technology. Whether those are one line, two, or a visible caption is the question.
