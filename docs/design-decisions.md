# Design decisions

The frontend's visual decisions, one line each, in the order the catalogue asks them. This file states
**what was decided**, not why: the reasoning, the comparison and the previews live in the working tree
and are not tracked.

A dimension marked **open** has no decision yet. Nothing here is derived from another answer, and no
agent's round is recorded as a decision — a decision exists when the operator gave it.

| # | Dimension | Decision |
|---|---|---|
| 1 | `metaphor` — What is the product's mental model? | **open** |
| 2 | `energy` — Energy: calm or charged? | Balanced |
| 3 | `technicality` — Register: technical or human? | Tool |
| 4 | `era` — Visual idiom: which design language? | Terminal / early computing |
| 5 | `voice` — Microcopy voice | Neutral product voice |
| 6 | `logo` — How present is the mark? | Mark + wordmark |
| 7 | `ground` — The ground | Warm black |
| 8 | `accent` — The accent hue | Emerald |
| 9 | `accent-count` — How many brand colours? | One accent + semantic |
| 10 | `scheme` — The palette pair: dark and light | Ink & emerald |
| 11 | `light-set` — The light set: values authored for the light ground | Deepen the recorded hues |
| 12 | `status` — The status palette | Conventional hue + glyph |
| 13 | `contrast` — Contrast floor | WCAG AAA (7:1 / 4.5:1) |
| 14 | `theme` — Light / dark policy | Follow the OS |
| 15 | `colour-hierarchy` — What carries hierarchy: colour or structure? | Type plus one rule |
| 16 | `pairing` — Type pairing strategy | Three families |
| 17 | `latin-face` — Latin text face | Inter |
| 18 | `thai-face` — Thai face and the bilingual relationship | Prompt |
| 19 | `display-face` — The display family | A serif for titles |
| 20 | `scale` — Type scale ratio | 1.333 (perfect fourth) |
| 21 | `base-size` — Base body size | 16 px |
| 22 | `measure` — Line length for prose | Full container width |
| 23 | `hierarchy` — How hierarchy is expressed | Size + weight + ink + space |
| 24 | `numerals` — Number style | Mono digits, slashed zero |
| 25 | `code-face` — Code relative to prose | Distinct mono on tinted ground |
| 26 | `shell` — The app shell | Persistent split pane |
| 27 | `width` — Content width | 1024 px |
| 28 | `grid` — Page grid | Single column |
| 29 | `density` — Density | Dense lists, airy statements |
| 30 | `nav-ia` — Top-level navigation | Three plain links |
| 31 | `home` — What the home page leads with | A landing above the map |
| 32 | `task-list` — How the task bank is presented | Table |
| 33 | `spacing` — Spacing scale | 4 px base |
| 34 | `radius` — Corner radius | 2 px |
| 35 | `elevation` — Borders, depth and layering | 2 px border |
| 36 | `texture` — Texture and ornament | Fine noise |
| 37 | `button-prominence` — Primary action treatment | Solid fill |
| 38 | `button-form` — Button shape and size | Rectangular, small radius |
| 39 | `input` — Text input style | Prompt line, `›` marker |
| 40 | `topic-chooser` — The topic chooser | Tokens above a filtered checkbox list |
| 41 | `selection` — Selection controls | **open** |
| 42 | `table` — Table treatment | Hairlines + sticky header |
| 43 | `difficulty` — Difficulty display | Number in the data, squares in the table |
| 44 | `empty` — Empty state | Nearest alternative |
| 45 | `loading` — Loading and waiting | Skeleton |
| 46 | `error` — Error presentation | Full error page |
| 47 | `error-page-layout` — The shapes of a playful error page | A terminal that admits it |
| 48 | `statement-layout` — Statement and editor arrangement | Resizable, collapsible split |
| 49 | `statement-mode` — Statement typography and tone | Mixed, one voice per section |
| 50 | `editor` — The code editor | Follow the page |
| 51 | `submit-placement` — Where submit lives | Floating action, with Ctrl+Enter |
| 52 | `verdict` — The verdict | The numbered list, opening in place |
| 53 | `sample-note` — The note under a worked example | Trace the example |
| 54 | `sample-io` — Sample input / output | Tabbed examples, input beside output, note under |
| 55 | `limits` — Limits and resources | Limits table |
| 56 | `motion-level` — Motion and the run | A win worth watching |
| 57 | `motion-duration` — How long one change takes | 400 ms |
| 58 | `motion-curve` — Which curve a change follows | Spring |
| 59 | `progress-anim` — Progress feedback | Count-up number |
| 60 | `sound` — Sound and haptics | Silent |
| 61 | `lang-switch` — The language switch | Header select |
| 62 | `locale-address` — How the address carries the locale | A path prefix per locale |
| 63 | `locale-first-visit` — What a first visit assumes | Follow the browser, fall back to the base |
| 64 | `lang-display` — When a translation is missing | **open** |
| 65 | `focus` — Focus indicator | 2 px accent ring |
| 66 | `text-size` — Text-size control | Browser zoom only |
| 67 | `theme-toggle` — Where the theme choice lives | Header icon |
| 68 | `reduced-motion` — Reduced-motion and forced-colours policy | Always honour |
| 69 | `task-card` — What a task card / row shows | Title + Difficulty number + Topic tags + Solved / attempted marker |
| 70 | `statement-sections` — Which statement sections exist | **open** |
| 71 | `verdict-fields` — What the verdict reports | **open** |
| 72 | `progress-metrics` — Progress metrics | **open** |
| 73 | `gamification` — Motivational mechanics | **open** |
| 74 | `header-info` — What the header carries | Three links plus search |
| 75 | `stage-card` — What a stage card shows | **open** |
| 76 | `print` — Printed and saved output | **open** |
| 77 | `breakpoint` — When the split collapses | **open** |
| 78 | `credits` — The credit economy | **open** |
| 79 | `code-family` — The code family the pairing created | **open** |
| 80 | `surface-ramp` — The surface ramp | **open** |
| 81 | `status-hues` — The four judgement hues | **open** |
| 82 | `muted-tone` — The muted tone against the contrast floor | Darken the tone to clear 7:1 |
| 83 | `statement-language` — The statement in another language | A control on the statement |
| 84 | `orientation-line` — What the table tells a reader above its first row | **open** |
| 85 | `paging` — Whether the bank is paged, and what the pager says | Paged, with a pager bar |
| 86 | `pager-anatomy` — What the pager is made of | Page numbers |
| 87 | `reference` — The library the terminal idiom follows | WebTUI |

Recorded: 72 of 87. Open rows are the questions still to ask.
