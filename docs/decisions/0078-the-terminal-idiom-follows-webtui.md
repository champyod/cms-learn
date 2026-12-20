# 0078 — The terminal idiom follows WebTUI

Status: accepted 2026-12-11 · decision by the operator

## 1. The gap this record settles

The record's fourth dimension decides the visual idiom: **terminal / early computing** (`era`, row 4 of
`docs/design-decisions.md`). What it never said is which existing library that idiom follows. Every page
since has been built from the record by hand on top of daisyUI, and nothing told a reader — or an agent —
that a maintained CSS library already implements the same direction, so a component could be styled from
its conventions or reinvented beside them. This record names the library.

## 2. The decision

| What | The rule |
|---|---|
| the reference | [WebTUI](https://webtui.ironclad.sh) — a modular CSS library that brings terminal user interfaces to the browser |
| the package | `@webtui/css` 0.1.10 (npm, published 2026-08-12), MIT licensed, monorepo `webtui/webtui` |
| the other packages | `@webtui/plugin-nf` (Nerd Font glyphs), `@webtui/theme-catppuccin`, `@webtui/theme-gruvbox`, `@webtui/theme-nord`, `@webtui/theme-vitesse`, `@webtui/theme-everforest`, and the declarative-layout plugin |
| how it is adopted | per component, row by row, through the record — never a wholesale swap in one commit |
| what daisyUI does meanwhile | stays. A component migrates to WebTUI when a recorded dimension's answer is implemented with WebTUI's treatment; until that commit, daisyUI keeps styling it |

## 3. What the library provides

Three facts define its shape, from the library's own documentation:

1. **Modular imports.** Stylesheet per component and utility; a page imports only what it renders.
2. **CSS layer precedence.** The host declares `@layer base, utils, components;` before importing, and the
   library styles inside those layers — so a host rule outside the layers wins without `!important`.
3. **Purist markup.** Components style bare elements and attribute selectors rather than demanding class
   names: `<button>`, `<mark fg-="foreground1">`, `<div box-="square">`, `<span is-="badge">`.

The theming model: four background levels (`--background0..3`) and three foreground levels
(`--foreground0..2`), plus component border tokens (`--box-border-color`, `--table-border-color`,
`--separator-color`) and font variables (`--font-size`, `--line-height`, `--font-weight-bold/normal`,
`--font-family`) on `:root` in the base layer. Dark is an attribute, `data-webtui-theme="dark"`, on `<html>`
or any subtree; theme plugins change the base palette and add named accents (`--red`, `--green`, …) that
components reference with variable fallbacks.

The signature utilities: `box-="square|round|double"` draws ASCII box-drawing borders with `::before` and
`::after`, `shear-="top|bottom|both"` lets a caption sit over the box edge, and the geometry is measured
in character cells (`ch`, `lh`) because the library assumes a monospace family — the same assumption the
record's numerals and code-face answers make (rows 24, 25). The component inventory: typography, accordion,
badge, button, checkbox, dialog, input, mark, popover, pre, progress, range, radio, separator, spinner,
switch, table, textarea, tooltip, view. `mark` highlights text with `fg-`/`bg-` attributes or `is-="mark"`
on any element.

## 4. The mapping

| WebTUI | Record | Ours |
|---|---|---|
| `--background0..3` | ground (7), surface ramp (80, open) | `--bg`, `--surface`, `--surface-2`, `--surface-3` |
| `--foreground0..2` | colour hierarchy (15) | `--text`, `--muted`, `--faint` |
| `--box-border-color`, `--table-border-color` | elevation (35), table (42) | `--border`, `--border-strong` |
| `data-webtui-theme="dark"` | theme (14) | the `prefers-color-scheme` light block in `web/tokens.css` |
| monospace assumption, `ch`/`lh` cells | numerals (24), code-face (25), code-family (79, open) | Arundina Sans Mono |
| theme-plugin accents | status (12), status-hues (81, open) | `--ok`, `--warn`, `--bad`, `--info` |
| `mark` | highlighted text under the status rule | a status hue plus its glyph, never hue alone |

Rows 79, 80 and 81 are **open**. WebTUI's three-foreground / four-background ramp and its named-accent
pattern are candidate answer shapes for them; this record lists them as candidates and decides nothing.

## 5. What we do not take

- **The font stack.** WebTUI defaults to a monospace family and assumes one. The record's three families
  (rows 16–19) and the mono face's Thai rules (row 18, and the `tokens.css` subset rule) are decided, and
  `--font-family` stays mapped to our own stack when the base layer lands.
- **The palette.** Its default light theme and every theme plugin are alternatives to the recorded one.
  The warm black ground, the emerald accent and the authored light set (rows 7–13) are operator decisions;
  a theme plugin is a different operator decision, and none was made.
- **The 1 px box.** The record sets elevation at a 2 px border (row 35). WebTUI's `--box-border-width`
  is a variable, so a box adopts the recorded weight when one is built — the library is not taken as the
  authority on weight.

## 6. Adoption

1. Install `@webtui/css` and declare `@layer base, utils, components;` before the library import in
   `web/app.css`, importing the base stylesheet only, so the token vocabulary exists without a single
   component changing appearance.
2. Migrate a component when the row that owns it is implemented: import that component's stylesheet,
   express the recorded answer through WebTUI's variables and attributes, and remove the daisyUI classes
   from the pages that row renders.
3. The port (`tools/port-templates.ts`) is untouched by this decision: it emits markup, and WebTUI's
   attribute conventions are markup, so a migrated component ports the same way the daisyUI one did.

## 7. What was rejected

- **A wholesale swap** — replacing daisyUI with WebTUI in one commit. It would move twenty components at
  once against a record that decides one row at a time, and no row has been decided through WebTUI yet.
- **Adopting a theme plugin** as the palette. The recorded palette is the operator's, authored to a 7:1
  floor; a plugin's palette is somebody else's.
- **Recording only the mark component.** The mark page prompted this record, but the decision the
  operator gave is about the library: its conventions, its theming model and its inventory are what the
  design now follows, and a one-component reference would leave every other component unanchored.
