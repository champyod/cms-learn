# List surfaces: the research plan

The record has settled typography, colour, motion and the shapes of single controls. It has
not settled the surfaces that are lists — and a list is not a stack of text. This plan says
what to research, in what order, and what a coverage must produce before a design card is
written for it.

## The rule this plan enforces

1. **Coverage before depth.** Each list surface is a coverage. Every coverage is broken into
   sub-areas, and a sub-area is researched before anything is proposed for it.
2. **Research inside research.** A sub-area is not one search: it is a coverage inventory
   (what exists today, with handles), then three or more independent sources per question,
   then the disagreements, then the merge.
3. **Disagreement is recorded, not averaged.** Two sources that conflict are both quoted
   with their dates; the proposal states which one it follows and why.
4. **No card without a render.** A proposal for a list is drawn on the real surface at the
   real width before the question is asked.
5. **One card, one property.** The bank's column priority is one card; its sort affordance is
   another; its density is a third.
6. **A coverage is closed only when** every sub-area carries either a recorded decision or a
   deferral with its reason in `design/review/deferrals.json`.

## What already binds every list

These are recorded, so research may not contradict them; it can only work inside them.

| Binding | Where |
|---|---|
| Bank rows are a table with hairline rules and a sticky header, four columns | decision 41 |
| Those four columns are Task, Difficulty, Topic, State — no other facts on the row | decision 69 |
| A verdict is a numbered list whose row opens in place, failed row open by default | decision 52 |
| The empty state names the nearest topic rather than a dead end | decision 43 |
| Loading is a skeleton in the shape of the final rows | decision 44 |
| Failure is a terminal page, not a strip | decisions 46, 47 |
| Topic filtering is one field whose caret filters a checkbox list | decision 40 |
| Judged states are a word first; colour is never the only carrier | WCAG 2.2 4.1.3, and the verdict rows |
| Thai rules: no uppercase as hierarchy, no synthesised italic, body line height ≥ 1.45, mono never subset | the repository invariants |
| Motion: 400 ms, spring, and both system accessibility requests honoured | decisions 57, 58, 68 |

## The coverages

| Coverage | Surface | Why it is a coverage |
|---|---|---|
| C1 | The bank | `api/templates/tasks.html` — the list a learner meets first, and the densest |
| C2 | Progress | `api/templates/progress.html` — per-stage rows over a longer history |
| C3 | The verdict's tests | `task.html`, recorded as a numbered list that opens in place |
| C4 | The admin roster | `api/templates/admin_home.html` — a learner table an operator scans, not reads |
| C5 | Settings | `api/templates/settings.html` — short labelled rows, the smallest list |

## C1 — the bank: sub-areas

| Sub-area | The question it must answer | Evidence needed |
|---|---|---|
| B1 Orientation | How does a reader know what they are looking at, in a row that carries four facts and no title bar? | header semantics, sticky behaviour, scan-path studies, at least three sources |
| B2 Column priority | Which column survives when the pane shrinks to a third of a laptop, and which is dropped rather than squeezed? | responsive table research, column-priority patterns |
| B3 State at a glance | How is a judged state read when the reader is scanning, not reading? | colour-independence rules, shape-plus-word patterns |
| B4 Sorting and filtering | What sort is possible on four columns, and where does it live without competing with the topic field? | sort affordance research, saved-state patterns |
| B5 Empty, loading, error | Already recorded at 43, 44 and 46 — this sub-area only checks they still hold in a table | re-verification, not new research |
| B6 Mixed script in tight rows | How do Thai and Latin share a 12.5 px row without one of them drifting or clipping? | font metrics, line-height and tracking evidence, numerals |
| B7 Keyboard and screen reader | What is the reading order of a grid that looks like a table but is drawn as rows? | table semantics research, focus order, announcements |
| B8 Density | How tall is a row, how many rows before a scroll region, and does the product ever need virtualisation? | density studies, measured row heights on this page |
| B9 Bulk selection | Does a bank need to select several tasks at once at all? | necessity test against the recorded flows |

## C2 to C5: sub-areas, at the same standard

- **C2 Progress** — per-stage rows over history: orientation across stages, progress made
  visible without a bar, empty and "no history" states, and the count-up number already
  recorded as the rung's behaviour.
- **C3 Verdict tests** — already recorded as a shape; research is limited to how the opened
  row behaves when the expected output is long, and how the list announces its changes.
- **C4 Admin roster** — operator scanning under time pressure: sort stability, status
  grouping, the difference between a learner row and a task row, and whether actions belong
  in the row at all.
- **C5 Settings** — the smallest coverage: label-and-value rows, the Thai/Latin pairing, and
  where a control that saves immediately differs from one that needs a button.

## The method per sub-area

1. **Inventory** — read the surface in the repository and record what exists, with `path:line`.
2. **Questions** — write down the question as a sentence a source could answer.
3. **Sources** — at least three independent ones per question: a standard, a measured study,
   and a shipped product that solves it (with the date of the claim).
4. **Conflict** — where sources disagree, both stand in the note with their dates.
5. **Proposal** — one shape, argued from the merged evidence, with what it gives up.
6. **Render** — the shape drawn on the real surface, at the real width, at 1x and at the
   narrowest the record allows.
7. **Card** — one property, the cost named, the recommendation first.

## Order of work

1. C1, sub-areas B1 to B3 — orientation, column priority, state at a glance. These decide the
   row's skeleton, and B6 and B7 are measured against that skeleton.
2. C1, B4, B6 to B9.
3. C3, then C2, then C4, then C5.

## What this plan does not cover

- Content authoring rules, which are the content model's business.
- The admin panel's own pages, which are outside this track.
- Any decision already recorded: research may confirm it, never quietly replace it.
