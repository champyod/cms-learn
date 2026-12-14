# 0070 The interactor is a program on two pipes, the way testlib runs it

Status: accepted 2569-12-14 · decision by the operator

## What was chosen

An interactive task carries an interactor, and the judge runs it the way testlib, Polygon, e-olymp and
Yandex Contest run one: the interactor is a separate program started with the case's input file as its
first argument, its standard output is wired to the contestant's standard input and its standard input to
the contestant's standard output, and its exit code decides the case — `0` means the interaction finished
and the checker runs next, `1` means the contestant lost the interaction, anything else is an interactor
failure and the case is reported as a system failure, not as a wrong answer. The answer file is the third
argument, and what the interactor writes to its log stream is read by the checker as the contestant's
output, so a task that needs both an interaction and a comparison keeps one comparison path.

## Why

`task_checker_kind` already reserves `interactive` (`deploy/schema/types.sql:50`), so the contract was
declared and never honoured; a row saying `interactive` today would make the judge feed a static input file
to a program that expects a conversation, and every case would fail or hang for a reason no reader could
find. Three independent judges implement the same four facts — the two-pipe wiring, the exit-code verdicts,
the input file as an argument, and the answer file — and all three document them: e-olymp (`interactor
input.txt output.txt answer.txt` with `< solution-output > solution-input`), Yandex Contest
(`TESTLIB_EXITCODE`, the same stream wiring), and testlib itself (`registerInteraction`, `inf`, `ouf`,
`tout`, `quitf(_ok/_wa)`). Adopting that contract means an interactor written for any of them runs here
unchanged, and the task statement a teacher already knows stays true.

## What this changes

Four steps, each with its own gate:

1. **Schema** — a task artefact of kind `interactor` beside the existing `checker` artefact, so a task row
   names both. The enum value is already there; only the artefact kind is added.
2. **Judge** — `judge/src/worker.cpp` starts the interactor instead of writing an input file when the
   checker kind is `interactive`: two pipes between the two processes, a timeout per turn as well as per
   case, and the exit code mapped to the verdict. This is where the deadlock is: both sides must flush
   after every message, and a stalled side is a timeout, never a hang.
3. **Pipeline** — a generator step writes the interactor beside the checker, and a task whose statement
   declares an interaction but whose draft has no interactor is refused by name rather than published
   broken.
4. **Proof** — two planted solutions against one interactor: a binary search that finishes inside the query
   budget passes, a linear scan that exceeds it is refused with the interactor's own message, and an
   interactor that exits `2` reports a system failure rather than a wrong answer.

## What it does not change

A standard, token or testlib task keeps its one-process path and its static input file. Nothing in the
existing checker path moves, and a task that declares no interaction is unaffected.

## What is not built yet

The four steps above. Until the judge step lands, `interactive` stays a reserved value no row may use, and
the registry row that promises it cites this decision rather than a gate.
