# AGENTS.md — cms-learn

Repo-level instructions for any agent working in this checkout. Read the hub-root `AGENTS.md` too:
this file only adds what is specific to `cms-learn`.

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
bun run gate:web           # web app: typecheck, tests, bank sweep, next build, served pages
bun run gate:web:falsify   # proves the bank sweep reddens on six broken banks
bun run gate               # content + references, in that order — this is what CI runs
bun run gate:all           # the above plus the web app and the deployment contract (needs docker)
```

A change to the web app owes `bun run gate:web`, not only `bun run gate`: `tsc` cannot see a page that
serves the wrong locale, and the content gate cannot see a renderer that drops a construct. Both are
in the web gate. The statement subset is one parser (`web/src/lib/markdown.ts`); do not add a second
markdown path — extend the subset there, and the content gate follows because it imports the same
parser.

A green `validate` with no falsification run is half the evidence. If you teach a gate a new defect
class, add its falsification case in the same commit — the harness is what proves the rule bites.

A reference solution needs an example set beside it: `content/tasks/<slug>/examples/N.in` and `N.out`.
`check:references` builds it under `-Werror` and diffs its output against those files, so "the
reference reproduces its statement's example" is proven rather than asserted. A task with a reference
and no examples fails the gate.

## Adding work

- One intent per commit. The message carries the **why** and, on a branch's first commit, the base it
  was cut from.
- A change to the content model goes in `docs/decisions/NNNN-<slug>.md` **in the same commit** as the
  code, with what was chosen, why, and what was rejected. A model change with no ADR is a change the
  next reader will undo.
- Status and counts live in the hub's `epics/003-cms-learn.md` and in `FEATURES.md`. When a feature
  lands, move its row — do not start a parallel list.

## Invariants (do not "fix" these)

1. **No level on a task or a module.** Tracks rank modules; tasks carry `topics` + `difficulty`.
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
- Install a host package, add a host script, or introduce a host environment variable. Automation
  ships as a container service or a CI job; the only permitted host interaction is a read-only mount.
- Commit a font, model or other vendored binary without its licence text beside it.
- Delete or weaken a falsification case to reach green.

## Where things live

| Path | Holds |
|---|---|
| `content/topics.json` | controlled topic vocabulary (id + TH/EN labels) |
| `content/modules.json` | areas + modules (`topics`, `prereqs`) |
| `content/tracks.json` | tracks → stages (`modules`, `difficulty` band) |
| `content/tasks/<slug>/` | `task.json`, one statement per locale, reference solution |
| `content/schema/` | JSON Schemas — strict, `additionalProperties: false` |
| `tools/validate-content.ts` | the content gate |
| `tools/falsify-content-gate.sh` | proof that the gate can fail |
| `tools/check-deploy.sh` | the deployment contract: exposure, isolation, pinning, Caddyfile, Prometheus |
| `tools/falsify-deploy-gate.sh` | proof that the deployment contract can fail (7 cases) |
| `tools/security-scan.sh` | Trivy: secrets, fixable CVEs, deployment hardening |
| `tools/falsify-security-gate.sh` | proof the scan catches planted defects (3 red, 1 clean control) |
| `deploy/` | single-server compose, Caddyfile, CrowdSec, backup + restore drill, runbook |
| `docs/infra/single-server.md` | sizing, threat table, operator checklist |
| `web/tokens.css` | design tokens (`judge mono`) |
| `web/src/lib/bank.ts` | the only reader of `content/` — page model, samples, locale resolution |
| `web/src/lib/markdown.ts` | the statement markdown subset: parser, renderer, text-preservation helper |
| `web/src/lib/i18n.ts` | the TH/EN dictionary — a missing key is a `tsc` error |
| `web/src/components/` | the shared surfaces both screens render |
| `design/` | static previews: chosen direction, twelve-row gallery |
| `docs/decisions/` | ADRs |
| `docs/content-model.md` | the model, the cache key, the serving policy |
| `FEATURES.md` | per-feature registry, shipped vs planned |
