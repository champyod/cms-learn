# AGENTS.md — cms-learn

Repo-level instructions for any agent working in this checkout. Read the hub-root `AGENTS.md` too:
this file only adds what is specific to `cms-learn`.

## Language of everything written here — complete as written, no earlier context needed

English only for repository work: commit messages, code comments, documents under `docs/`, gate
output, and any text added to a tracked file. Thai appears only inside Thai content — `statement.th.md`,
Thai option labels in `content/`, and Thai copy that the product shows a Thai reader.

Never Chinese, Japanese, Korean, or any other script in a tracked file, a commit, a comment, or a
chat report. A character that arrives from a prompt, a fetched page, a teammate, a model, or another
file is not permission to use it: copying it in is a defect, not a translation.

The test, applied to every file before staging: **if one Han, Hiragana, Katakana or Hangul character
is present, the file is wrong.** This covers table cells and rating words that a document, a review
report, or a chat answer carries.

## What this repo is

A learning platform for competitive programming: one shared task bank, two student-chosen paths
(USACO ladder, IOI path), its own `isolate`-based judge. It is **not** the contest system — nothing
here reads or writes contest data.

`content/` is the single source of truth. Services render it; none of them may hardcode a module, a
topic tag, a track order, a limit, or a string that already exists in the content model.

## Gates — run before every commit that touches content, and before claiming any lane green

```bash
bun install                # once, or after package.json changes
bun run validate           # content integrity; prints the counts it scanned
bun run validate:falsify   # proves the content gate can fail
bun run check:references   # every reference builds under -Werror and passes its own examples
bun run check:references:falsify
bun run check:deploy       # compose contract: exposure, isolation, pinning, Caddyfile, Prometheus
bun run check:deploy:falsify
bun run check:cpp          # CMake presets build under ASan+UBSan, ctest runs the examples, clang-tidy analyses
bun run check:cpp:falsify  # proves the gate catches a use-after-free, an overflow, a warning and a tidy-only defect
bun run check:live         # the [live] Catch2 cases and the 12 Wave 7 service suites against a scratch PostgreSQL cluster; a skipped or empty selection fails
bun run check:judge        # a claimed submission becomes one verdict through compile, run and checker
bun run check:visibility   # the serving query hides a task visible to nobody and serves a granted one
bun run gate               # content + references, in that order — the same gates CI's content and reference jobs run
bun run gate:all           # the above plus the deployment contract (needs docker) and C++ safety
```

A green `validate` with no falsification run is half the evidence. If you teach a gate a new defect
class, add its falsification case in the same commit — the harness is what proves the rule bites.

A reference solution needs an example set beside it: `content/tasks/<slug>/examples/N.in` and `N.out`.
`check:references` builds it at `-O2` with no sanitizers and diffs its output against those files — the
contest-like configuration, where optimisation can expose behaviour a sanitizer build masks. `check:cpp`
runs the *same* examples again through ctest, but under ASan + UBSan: same evidence, different question
("does it still compute the right answer when optimised" vs "does it stay inside memory when run").
Neither replaces the other, and a task with a reference but no examples fails both.

## Lanes in this repo

Work lands on `main`, one commit per step, and lanes exist beside it: the branch list measured on
2026-12-14 is in "Git truth" below, and it is the list to trust over any older sentence in this file.

A lane is for when two agents must change the same component at once and a shared working tree would
make them overwrite each other. Then:

- A lane branch is `learn/<area>/<topic>` — `learn/judge/grading`, `learn/content/pipeline` — and its
  worktree lives at `<hub>/.worktrees/learn-<area>-<topic>`: `learn/frontend/design` sits in
  `<hub>/.worktrees/learn-frontend-design`.
- Never use a bare `feat/` or `docs/` prefix here. This hub holds another project whose lanes are named
  that way, and a branch called `feat/task-view` in a shared listing says nothing about which project it
  belongs to.
- Cut a lane from `main`, and say the base in the lane's first commit.

If a lane is cut, say so in `STATE.md`; otherwise a reader has to guess whether a missing branch means
"not started" or "not needed".

## Agent crew

Canonical user-global rules: `~/.agents/AGENTS.md`; skills `crew-workflow`,
`coding-preferences`, `git-workflow` under `~/.agents/skills/`. Read-only roles survey and review;
the builder is the only writer; the checker verifies on command output, not self-reports. Claims
live in `~/.agents/agent-hub/<slug>/CLAIMS.md` and apply here like anywhere else.

## Git truth (verified 2026-12-14)

- Work lands on `main`, one commit per step. Beside it on that date: local `learn/frontend/design`
  (checked out in `<hub>/.worktrees/learn-frontend-design`), `learn/frontend/design-local-block` and
  `learn/generator/specification`; remote `learn/ci/manifest-proof`, `learn/frontend/design`,
  `learn/frontend/design-dev-server`, `learn/web/island-rebuild`, and one branch carrying the bare
  `feat/` prefix the rule above forbids (`feat/task-view`) — it predates the rule, is not a pattern to
  copy, and is named here so a reader does not treat it as permission.
- A lane exists only when two agents must change one component at once: branch
  `learn/<area>/<topic>`, worktree `<workspace>/.worktrees/learn-<area>-<topic>`, cut from `main`,
  base stated in the lane's first commit.
- Commit subject: sentence-case imperative, no `type(scope)` prefix (matches `git log`). The body
  carries the why and, on a lane's first commit, the base it was cut from.
- Review before push: a push happens only after the diff has been read locally end to end and the
  gate is green. No `WIP:` prefix — a step that is not finished stays uncommitted. One push per
  finished topic, not one per commit.
- One intent per commit; no trailers; no secrets; run the gates above before a content commit.
- Re-verify with `git -C cms-learn branch -a` and `git -C cms-learn worktree list` before trusting
  this section.

## Local overlay

`AGENTS.local.md` is gitignored and holds machine-specific paths and personal notes only. Nothing
from it is ever copied into a tracked file.

## Orchestration

One deliverable is one epic; an epic is steps; a step ends in exactly one commit. Inside a step several
agents may work at once, but only across a boundary that was fixed before any of them started.

### The board

`~/.agents/agent-hub/-mnt-dev-Coding-Github-Contest-Management-System-cms-learn/` is the ownership board.
`CLAIMS.md` is the part that matters: before editing, claim the exact paths the step will touch, and
release them when it lands. A path held `active` by a different `Run` is live work — report the
conflict, never resolve it by editing first. `DECISIONS.md` holds the patterns every parallel agent
must follow; `STATE.md` says what is in flight.

### Contract before fan-out

A step with more than one writer starts with main freezing the contract: the headers, the schema, the
route shapes, the settings keys. Each dispatch then carries that contract plus its own path list, and
one instruction that outranks the task — **if the contract has to change, stop and report**, never edit
a shared header so that your slice compiles.

### Perspectives before the writer

Every step that is not a mechanical edit gets at least two independent read-only perspectives before
implementation, answering different questions: what is wrong with the plan, what evidence contradicts
it, what the reader will actually see. They run in parallel, and their disagreement is recorded in the
step's decision rather than averaged away.

### The production contract

`production` is the only writer, and its dispatch is the narrowest in the system:

| Field | Content |
|---|---|
| directory | the absolute path of this checkout |
| unit | one step, and the epic it belongs to |
| in scope | the exact paths, matching the claim rows |
| starting state | what exists now, with `file:line` |
| target state | what must exist when it returns |
| forbidden | paths outside the list, refactors, new dependencies, new settings keys |
| stop | a contract change, a missing prerequisite, an ambiguity that changes the design |
| proof | the command that must exit zero, and its output |

It returns that output. A summary of what it believes it did is not evidence.

### The join

Main integrates, runs the step gate once, and commits once. `checker` then walks the contracts in both
directions — does the higher layer provide exactly what the lower consumes, and does the lower handle
every state the higher can produce. A step whose delivered approach differs from the approved one is a
finding, not a variation.

## Adding work

- One intent per commit. The message carries the **why** and, on a branch's first commit, the base it
  was cut from.
- A change to the content model goes in `docs/decisions/NNNN-<slug>.md` **in the same commit** as the
  code, with what was chosen, why, and what was rejected. A model change with no ADR is a change the
  next reader will undo.
- Status and counts live in the hub's `epics/003-cms-learn.md` and in `FEATURES.md`. When a feature
  lands, move its row — do not start a parallel list.

## Code style

- **Symbols, not keywords, for operators.** Write `&&`, `||`, `!`, `^`, `&`, `|`, `~` — never
  `and`, `or`, `not`, `xor`, `bitand`, `bitor`, `compl`. Both forms are valid C++, so this is a
  readability choice, and a rule applied to half the tree is worse than either style applied to all of
  it: the whole tree follows it, and so does any generator that emits code.
- The rule is about operators. English prose in a comment or a message stays prose — `"a stale or
  repeated snapshot is refused"` is a sentence, not an operator.
- **Case:** PascalCase types; snake_case functions and variables; snake_case enumerators
  (`ErrorCode::invalid_argument`); UPPER_SNAKE constants (`SEAL_KEY_BYTES`).
- **`struct` for data, `class` for an invariant.** `struct` is a passive aggregate whose members may
  vary independently — row types, bounds, requests, views — so a caller brace-constructs it and reads
  its fields. `class` means the type protects something: private state, a virtual interface, an
  invariant. It carries `public:` for exactly the part meant to be open.
- Neither keyword changes layout, codegen or ABI. A `class` with no `public:` makes its members
  private and stops brace-initialisation from compiling, and that is the whole mechanical difference.
  No gate checks the choice — the curated `clang-tidy` set keeps analyzer, bugprone and performance —
  so review is what holds it.
- **Predicates** take `is_` / `has_` / `should_` / `can_`; **accessors** stay bare nouns (`text()`,
  `version()`). **Private members** end with an underscore; locals never do.
- **Abbreviations:** spell them out. The allowlisted acronyms are `id`, `url`, `json`, `http`, `db`.
- **Comments:** Doxygen tags — `@brief`, `@param`, `@return` — on **public declarations only**, never
  restating what the name already says, and nothing inside a function body. A non-obvious line gets one
  `//` WHY comment and no more.
- **Includes:** standard library, then third-party, then this project's headers; alphabetical within a
  group, groups separated by a blank line.
- **No hardcoded configuration, and fail loudly.** A missing or malformed fact stops the process and
  names every such key in one message. Never fall back to a default, and never print a secret's value.

## Languages, one job each

- **C++** decides judgement of student code: testlib checkers, reference solutions, the judge
  supervisor. Nothing above testlib re-derives a verdict.
- **TypeScript** orchestrates and parses tool output: `tools/cpp/gate.ts` drives cmake and reads
  clang-tidy, `validate-content.ts` runs `ajv`, the renderers emit text.
- **Shell** asserts facts about files and containers: the `check-*.sh` gates hand the work to
  `docker`, `trivy`, `pgschema` and `curl`.

Do not port a gate to C++. `validate-content.ts` asserts things that need a schema engine and uses
`ajv` today; hand-rolling one is the cost, and no mature C++ equivalent exists. `tools/cpp/gate.ts`
would have to be compiled by the very toolchain whose breakage it exists to detect, and
`cmake/ProjectSettings.cmake` already refuses to configure under anything but the pinned compiler.
`docs/decisions/0006` rejects the nearest version of this argument — porting the content gate to
Rust — for the same reason: it buys language purity, not a better gate.

## Resources

- **Check what `/tmp` is before trusting it.** On a machine where `findmnt -no FSTYPE /tmp` prints
  `tmpfs`, every staged tree and every build under it is RAM. Point scratch elsewhere:
  `export TMPDIR=$HOME/.cache/cms-learn-tmp`.
- **Two falsification harnesses share `~/.cache/cms-learn/falsify`.** `tools/cpp/falsify.ts` owns the
  root's `run.lock` and refuses to start below 8 GiB free; `tools/falsify/runner.ts` owns the `tools/`
  subdirectory, its `tools/run.lock` and the `tools/cms-learn-tools-falsify-*` trees it stages, and has
  no free-space floor. If a root is busy, a run is live — wait. Never delete a tree either is holding.
- **Do not poll a background job with `sleep N`.** Launch it in the background and let the completion
  notice arrive: a sleeping shell holds a slot for minutes and can read a half-written file.

## Invariants (do not "fix" these)

1. **No level on a task or a tag.** A route is stages of tags with a difficulty band; a task carries `topics` + `difficulty`.
   Putting a level back makes one task rank differently per track and duplicates the corpus.
2. **Reachability is checked.** A task no track stage can serve fails the gate. That is the point,
   not a bug to work around.
3. **`published` requires machine evidence.** Never hand-edit a task to `published`, and never
   weaken the verification rule to make a bank pass.
4. **One token source.** `web/tokens.css`. Tailwind or any component library maps to those
   variables; a second palette file is the duplicated-design-system defect.
5. **Thai rules:** no uppercase-as-hierarchy, no italic synthesis, body line-height ≥ 1.45, and the
   mono font is never subset by `unicode-range` (Latin would fall back to the system mono and mixed
   Thai/Latin columns drift).
6. **No fallback content.** A missing statement or an unverified task must fail loudly, never render
   a placeholder a student would read as real material.

## Never

- Invent endpoints, commands or screens. If it is not in the tree it does not exist — write "not
  built" instead of a plausible description.
- Install a host package or introduce a host environment variable in **production**. Production is
  containers only: every service, including schema apply, is an image pinned by digest, and a host
  package is a deployment decision to raise rather than an implementation detail to add.
- Commit a font, model or other vendored binary without its licence text beside it.
- Delete or weaken a falsification case to reach green.
- Force-push a rewritten branch. History is not rewritten; a finished subject is finished in a later
  normal commit that says so.

## Where knowledge lives

| What | Where | Published |
|---|---|---|
| What the system does, and the architecture it was chosen for | `docs/` | yes |
| Why an option was compared, measured and rejected; session memos | `.agents/` | no, untracked |
| A code trap a reader could trip by simplifying | one short line in that file | yes |

The default is **no comment in code**. If the reason is architectural or behavioural it belongs in
`docs/`; only a code-level trap — one whose absence causes a defect a reader cannot infer — earns a
single short line above it, never a block, never a banner, never a narration of what the line does.

Dev tooling is the one place a native install is allowed, and it must work on Arch, Debian, Fedora,
macOS and Windows: prefer the container, discover `pacman`/`apt`/`dnf`/`brew`/`winget`/`scoop`, and
fall back to the pinned release binary for the detected OS and architecture.

## Where things live

| Path | Holds |
|---|---|
| `content/topics.json` | controlled topic vocabulary (id + TH/EN labels) |
| `content/tracks.json` | tracks → stages (`tags`, `difficulty` band) |
| `content/tasks/<slug>/` | `task.json`, one statement per locale, reference solution |
| `content/schema/` | JSON Schemas — strict, `additionalProperties: false` |
| `tools/validate-content.ts` | the content gate |
| `tools/falsify/cases/content.ts` | proof that the content gate can fail (14 defects + the honest bank) |
| `tools/check-deploy.sh` | the deployment contract: exposure, isolation, pinning, Caddyfile, Prometheus |
| `tools/falsify/cases/deploy.ts` | proof that the deployment contract can fail (7 cases) |
| `tools/security-scan.sh` | Trivy: secrets, fixable CVEs, deployment hardening |
| `tools/falsify/cases/security.ts` | proof the scan catches planted defects (3 red, 1 clean control) |
| `core/` | the shared C++ library: capabilities, settings, schema access, errors |
| `references/` | testlib checkers and reference solutions, built and run by `check:cpp` |
| `cmake/` | compiler options and sanitizer configuration, declared once |
| `tools/cpp/gate.ts` | the C++ gate: presets, ASan + UBSan, ctest, clang-tidy |
| `tools/cpp/falsify.ts` | proof the C++ gate catches a use-after-free, an overflow, a warning and a tidy defect |
| `deploy/schema/` | the only DDL, linked by `main.sql`; `docs/schema.md` holds its invariants |
| `docs/plan.md` | the build order: epics, steps, gates |
| `docs/dependencies.md` | every package, image and tool with its version and licence |
| `deploy/` | single-server compose, Caddyfile, CrowdSec, backup + restore drill, runbook |
| `docs/infra/single-server.md` | sizing, threat table, operator checklist |
| `web/tokens.css` | design tokens (`judge mono`) |
| `design/` | the mark and its variants; `logo-brief.md` states what it carries |
| `docs/decisions/` | ADRs |
| `docs/content-model.md` | the model, the cache key, the serving policy |
| `FEATURES.md` | per-feature registry, shipped vs planned |
