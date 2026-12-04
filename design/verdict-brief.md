# The verdict, before it is chosen

This note settles what the verdict has to survive before any shape is recorded. It is
evidence for the decision, not the decision: the record still holds `verdict` open, and
every value named here comes from the repository or from a published rule, never from
preference.

## What the record already fixes

The verdict is read on the task page the record already describes: the resizable,
collapsible split (decision 48), each statement section in its own voice (decision 49), and
the editor taking the page's own colours (decision 50). The verdict therefore always
arrives inside the right-hand pane, never on a page of its own, and its width is whatever
the learner left the pane at.

## What a task can contain

`content/schema/task.schema.json` makes `subtasks` an array of at least one item. Each
subtask carries `position`, `points`, and optional `min_n`, `max_n`, `value_min`,
`value_max` — the bounds of the tests it holds. Nothing in the schema caps how many
subtasks exist or how many tests one subtask holds, so the verdict cannot assume four
tests, or one subtask, or that every subtask is the same size.

That gives four sizes the verdict must survive, and they are not one design:

| Size | What the pane has to show | Where a single shape breaks |
|---|---|---|
| 1 subtask, a few tests | which test failed, and why | none — this is the shape every judge is designed on |
| 1 subtask, many tests | whether the failure is early or late | a list of rows becomes a scroll with the failure somewhere inside it |
| many subtasks, few tests each | which subtask was lost, since the points live there | a flat list loses the subtask boundary that explains a partial score |
| many subtasks, many tests each | both at once | any single row or single cell layout spends the pane on one of the two |

The width is the second axis. The pane can be dragged to roughly a third of a laptop, and
on a phone the whole page is one column. A run drawn left to right cannot simply shrink: at
a hundred tests and a narrow pane the cells would be smaller than a touch target and the
row would scroll sideways, which is the one thing a result must never do.

## What the rules require, independent of shape

1. **The result is a status message.** WCAG 2.2 success criterion 4.1.3 requires that a
   status message be programmatically determinable without receiving focus
   (`role="status"` or `aria-live`), because the verdict arrives while the learner is still
   in the editor. A shape that only changes colour and an icon announces nothing.
2. **The state may not rest on colour alone.** The three states in use — accepted, wrong
   answer, time limit exceeded — are currently red, green and yellow. At ten pixels a cell
   has no room for a glyph, so at that density the group's own word ("1 failed",
   "passed") must carry the state and the cells only add position.
3. **The order is read, not hovered.** A cell can carry a `title`, but a title is not
   available on a phone and not available to a keyboard user. Whatever the cell cannot say,
   the group header must say.
4. **Nothing scrolls sideways.** A verdict that needs horizontal scrolling hides the very
   test it exists to point at.

## How the sizes distribute

The grouping is not cosmetic: `points` belong to a subtask, so the score is read per
subtask and the subtask is the unit a learner acts on. That settles the hierarchy:

- **Subtask first, always.** It is the only level that carries points, so it is the only
  level that can explain a partial result.
- **Test second, and only where there is room.** Nothing in the record gives a single test
  a meaning of its own; the learner reads the failing test to debug, not the passing ones.
- **The first failure is the one cell that gets a distinct shape**, because it is the one
  place a learner acts.

## What motion may and may not add

The record keeps motion as its own dimension, so this note does not choose it. It states
the two bounds any motion for the verdict must respect:

- **Motion may mark arrival, never progress through the tests.** A run of a hundred cells
  that fills one by one takes longer than the run itself on a real judge and turns a result
  into a waiting screen.
- **Motion must be off under `prefers-reduced-motion`**, and the result must be complete
  and legible when it is off, not merely still.

## What this leaves open, and what it rules out

- Ruled out: any shape that scrolls the run sideways; any shape where colour alone carries
  the state; any shape that drops the subtask boundary when subtasks exist; any shape whose
  cells change one at a time.
- Still open: how many cells a group shows before it stops drawing them individually, and
  what the verdict does while the run is still going, which belongs with the loading
  decision already recorded (skeleton in the result area).
