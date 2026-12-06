# Design review studio

A decision instrument for the whole frontend, not a proposal. It exists because every visual choice in
this product was made by an agent or inherited from a token file, and the operator asked to make those
choices themselves — with every alternative visible, the reasoning stated, and nothing preselected.

The shipped product is unchanged by anything in this directory.

## Open it

Serve it with its own server, which is in this directory:

```bash
bun design/review/serve.mjs --port 8766
```

`/` answers with the page, `/current` with the pointer and `/answers` with the record, so the page
keeps one address. A plain static server does not do those three mappings, and a bind that fails
because a stale server holds the port exits quietly — the page then looks stale.

The page follows the theme decision: opened in a light OS it renders the recorded light set, opened in a
dark one it renders the dark set. Both faces come from `answers.json`, never from a scheme written into
the stylesheet.

Free text sits under the chips, because an option list is a hypothesis about the answer and the
answer may be none of them: typing replaces the choice, and a chip click clears the text, so the record
never holds two answers for one decision.

The page is **one live preview**: a strip naming the current decision and its choices, and below it
the real product page. Click a choice and the page changes; nothing is rendered twice, and there is no
index, layer list or navigation panel. The review moves one decision per screen, in chat, and the page
follows it.

The page has one address — the server's root. It reads `/current` (a one-line text file beside this
README) to know which decision is on screen, so advancing the review is a one-number edit and the
address never changes.

The review chrome is deliberately plain grey. Styling the instrument in the product's own palette
would make every option look worse than "what already exists" and bias the answers.

## What is in it

Twelve layers, 81 dimensions, 518 options. Each option carries the design-theory lens it trades on
(Hick, Fitts, Gestalt, WCAG, reading measure, goal gradient, split attention, and so on), and each
dimension carries a short comparison and, where one exists, what the shipped product does today.

Counts are read from `catalogue.js` and checked by `check-docs`, which fails when this sentence and
the catalogue disagree.

## How to answer

- Every dimension accepts one option (or several, where marked **multi-select**).
- Every dimension also has a free-text field. If the real answer is not on the list, write it; that is
  a valid answer and the list stays open rather than pretending it was complete.
- Nothing is preselected, including dimensions where the current product already has an answer.
  "Today" is context, not a default.
- Options that conflict with a recorded invariant or ADR are shown with a warning. They are not
  removed: reopening an invariant is a legitimate decision, it just has to be a deliberate one.
- Answers persist in this browser's localStorage only. **Download decisions** writes them as Markdown;
  the answer is also given in chat, which is what actually gets recorded.

## What happens to an answer

Nothing is implemented from a click. The decisions are grouped into the layers above, and each layer
that changes the product becomes one ADR in `docs/decisions/` **in the same commit** as the code, per
`AGENTS.md`. A dimension answered "keep what exists" is recorded too, so the next reader knows it was
decided rather than forgotten.

Style choices that do not change the content model can be implemented directly once chosen
(`web/tokens.css` remains the single token source). Choices that reopen an invariant — a level on a
task, a placeholder in place of missing content, a second palette — need the ADR first.

## Who decides

**Every design decision is a question call from the operator. One decision per call, never two in one.**

An agent does not decide a design question, does not pick a row, and does not derive an answer from
another decision — not even when the derivation looks forced by a floor or an earlier choice. What an
agent may do is measure: state the candidates, render each one for real, put the ratio or the cost beside
it, and ask.

The previews come before the card: open the decision in the instrument, render every option, and show the
real result in the chat. A card with no preview is a card the operator cannot answer.

Nothing is bundled. If a question needs two answers, it is two calls.

## The runner

Every script here runs on **bun**, the same runner the repository already uses for its own tools. They are
dependency-free `.mjs` files, so bun executes them with no install step and no second toolchain:

```bash
bun design/review/serve.mjs --port 8766
bun design/review/check-record.mjs
bun design/review/apply-tokens.mjs --check
```

`gen-tokens.mjs` and `apply-tokens.mjs` spawn their children with `process.execPath`, so a bun parent runs
bun children and nothing falls back to another interpreter.

## The record's shape

A build session reads three files and needs no prose to parse them:

```json
// answers.json — one entry per decided dimension, holding the chosen option id(s).
// A fields decision answers with more than one id; every other decision answers with exactly one.
{ "ground": ["warm-dark"], "task-card": ["title", "difficulty"] }

// deferrals.json — the reason a dimension is deliberately not decided.
// check-record refuses a deferral with no line here, and a line whose dimension is answered.
{ "radius": "the corner and the border weight are read together, so one waits for the other" }

// conflicts.json — a chosen option that reopens an earlier decision, and what was accepted instead.
{ "measure": [ { "reopens": "the reading window", "accepted": "full column width", "why": "…" } ] }
```

Every id in `answers.json` must exist in `catalogue.js`, and `check-record` fails when one does not,
which is what stops the record drifting into names the option space never had.

## Files

| File | Holds |
|---|---|
| `index.html` | the shell: the strip, the stage, and the product page's styles |
| `review.js` | which dimension is on screen, the choice strip, the live page, storage |
| `catalogue.js` | the option space: layers, dimensions, options, theory notes, invariant flags |
| `answers.json` | decisions taken so far, published beside the page so it opens on the current record |
| `current.txt` | which decision the page is showing, one number |
| `deferrals.json` | the reason for a dimension deliberately deferred, because an empty answer cannot carry one |
| `conflicts.json` | conflicts the operator accepted, each naming the decision it reopens |
| `serve.mjs` | the server: `/` is the page, `/current` and `/answers` are the record |
| `gen-tokens.mjs` | derives the tokens the record can produce and names the roles it cannot |
| `apply-tokens.mjs` | writes `web/tokens.css` from the record, refusing when a name the app consumes would be undefined |
| `check-instrument.mjs` | the instrument itself: the product page must take its ground, ink, type and size from the record, never name a palette of its own |
| `check-catalogue.mjs` | the option space itself: ids, question, at least two options, and the design-theory reason every option must carry |
| `check-record.mjs` | the record against its own floors, its ids, and its deferrals |
| `check-docs.mjs` | the ADRs against the record, in both directions |
| `check-tokens.mjs` | the derived tokens against the record |
| `check-consistency.mjs` | a role stated twice, resolved to the dimension that owns it |
| `check-coverage.mjs` | every class the templates use, traced to a dimension that answers it |
| `check-templates.mjs` | the decisions that change a template's structure, against what the templates render |
| `falsify.mjs` | one planted defect per check, proving each can fail |
| `README.md` | this protocol |

`catalogue.js` is data only and decides nothing. `review.js` holds one `APPLY` entry per decision
that can change the preview; a decision with no entry shows today's page and says so in the strip.

The checks are the track's own gate. Run them before claiming anything green:

```bash
bun design/review/check-instrument.mjs
bun design/review/check-catalogue.mjs
bun design/review/check-record.mjs
bun design/review/check-docs.mjs
bun design/review/check-tokens.mjs
bun design/review/check-consistency.mjs
bun design/review/check-coverage.mjs
bun design/review/check-templates.mjs
bun design/review/apply-tokens.mjs --check
bun design/review/falsify.mjs
```

A red check is expected while dimensions are open: what matters is that each red line names an
unanswered dimension rather than a defect in the tools.
