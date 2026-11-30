# BRIEF — read this first

This file is the front door for any session that picks up the frontend design track. It is short on
purpose: the long memory is beside it in `design/HANDOFF.md`, and the option space is
`design/review/catalogue.js`.

## The end goal — the actual finish

**A recorded set of frontend decisions complete enough that a build session can implement the product
without asking one visual question**, backed by the code those decisions require.

Done means all five, each with evidence:

1. every dimension in `design/review/catalogue.js` is **answered**, or deliberately deferred with a
   reason written in `design/review/deferrals.json`;
2. `design/review/answers.json` and `docs/decisions/` **say the same thing**, checked both ways;
3. **`web/tokens.css` is generated from the record** (`node design/review/apply-tokens.mjs`), not hand-edited;
4. **the page templates carry the recorded structure** (`api/templates/*.html`, regenerated through
   `bun run tools/port-templates.ts`, never edited by hand);
5. the repo gates pass: `validate`, `check:registry`, `check:references`, `vocab:gate`, `port-templates --check`,
   plus the schema gate and its falsification step.

Not done while any of the five is red. The record is at **33 of 76** — see `design/HANDOFF.md` for the count
and `design/review/current.txt` for which decision is on screen.

## The workflow — design, then a team, then the operator

```
main session  →  one decision per turn, with renders  →  recorded in answers.json
      ↓
board topic   →  one deliverable per task
      ↓
AgentTeams    →  implements from the record, one reviewer
      ↓
operator      →  confirms the real product
```

The main session never implements; it decides with the operator and records. The team never invents a
design; it implements what the record says and reports what the record does not say.

## How to ask — the protocol, in eight rules

1. **Every design decision is a question card. One decision per card.** Never two in one.
2. **Show the real render before the card.** Every option rendered, real content, both light and dark.
   A card with no preview is a card the operator cannot answer.
3. **Two to four rows, each with its cost in one line, the recommended row first.** The free-text row is
   always there, so an answer that is none of the rows is still possible.
4. **Never prune.** When a decision has more than four options, the instrument carries all of them live;
   the card carries four and the operator names any other option in chat.
5. **Never decide it yourself.** No design answer is derived from another decision, from a floor, or from
   what looks forced. Measure, show, ask.
6. **One known exception is budget, not permission:** with no answer twice, the operator may say
   `assumed: <field> = <value>` — never for a design decision, which simply stays open.
7. **Never ask in prose.** Options live in the card's rows; a paragraph of choices is a defect.
8. **Never ask for facts.** File contents, counts, git state and what a check said are looked up, never asked.

## When to ask, and when to end

**Ask** when the fork changes what the record or the product contains and only the operator can choose:
a design preference, information on a page, a scope, a schema, a trade-off.

**Do not ask** about anything else: facts, process, order, "shall I continue", or a case where one option
clearly wins on the result — then take it, and state `assumed:` in one line.

**End a response** only when the work is finished and verified, when the operator's click or install is
needed, or when told to stop. A failed tool is never a stop: change the method first.

## Human-first, and not limited by what is stored

**Every preference is the operator's, including the ones that are not visual:** the words on a page, the
information a row carries, the backend behaviour behind it, the fields stored.

The current store is **not** a limit. When the best design needs data the product does not keep yet, the
design decision says so, the fields are named, and the schema work becomes its own deliverable. A design
that fits today's tables by dropping what would make it better is a defect, not caution.

## Where the state is

| What | Where |
|---|---|
| every decision, its question, options, context, theory | `design/review/catalogue.js` |
| what is decided | `design/review/answers.json` |
| why something is deferred | `design/review/deferrals.json` |
| accepted conflicts | `design/review/conflicts.json` |
| which decision is on screen | `design/review/current.txt` |
| the live instrument | `node design/review/serve.mjs --port 8766`, then the root address |
| the long memory, counts, checks, gaps | `design/HANDOFF.md` |
| the rules a build must follow | `docs/decisions/0065`, `0066`, `0067` |

Run the checks before claiming anything green:

```bash
node design/review/check-catalogue.mjs
node design/review/check-record.mjs
node design/review/check-docs.mjs
node design/review/check-tokens.mjs
node design/review/check-consistency.mjs
node design/review/check-coverage.mjs
node design/review/check-templates.mjs
node design/review/check-instrument.mjs
node design/review/apply-tokens.mjs --check
node design/review/falsify.mjs
```

A red line is expected while decisions are open: what must never happen is a red line caused by the tools
themselves. Each red line names an unanswered decision, or it is a bug to fix.
