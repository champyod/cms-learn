# Build order

Epics are deliverables. Steps are one commit each. Subsections are structure inside a step and never
commit on their own. Nothing above a step is dispatched to anyone.

Every step ships a gate and a falsification case; a step with neither is not done.

## Where the build stands

| Epic | State | What proves it |
|---|---|---|
| E1 one schema source, one stack, one upgrade command | **built** | `gate:fast` renders the plan, applies it and compares the fresh render with the committed one; `check:deploy` and `check:upgrade` belong to the full tier, and the fast tier's closing line says so |
| E2 api skeleton | **built** | `gate:fast` passed `cpp build, unit, live and end-to-end cases`: 63 targets built, 265 cases passed, 0 findings |
| E3 identity and authority | **built** | the same run passed `database` and `live database cases`, which carry the authority and account cases |
| E4 content and serving | **built** | `content` scanned topics 33, locales 486, tracks 2, stages 8, levels 4, tasks 2; `query plan` and `visibility` passed |
| E5 judge | **built** | `judge` and `verifier` passed in the same run |
| E6 web | **built** | `templates` matched 13 pages; `render` passed |
| E7 generation pipeline | **built** | `generator`, `publish` and `generation barrier` passed: a job is driven to `done` through the certificate the certifier wrote |
| E8 continuous integration | **partly built** | `.github/workflows/ci.yml` runs both tiers and `check:ci-parity` passed; CI never deploys — a tag marks a version and an operator deploys from their own machine (F-068) |

The numbers in this table are the fast tier's own lines, printed by `bun run gate:fast` in this tree:
`28 passed, 1 failed, 0 refused, 0 not run`. The one failure is the security scan, which refuses with
`docker is required` and asks for nothing else, so the line names the requirement rather than a defect.
Beside it: the content gate printed topics 33, locales 486, tracks 2, stages 8, levels 4, tasks 2;
`check:cpp` printed 63 targets built and 265 cases passed with 0 findings; `check:island` matched the
rendered solver HTML; `check:settings` printed 113 settings that fit the catalogue against 111 the code reads, with 2
catalogued settings unread and each reason named; `check:registry` printed 72 shipped, 1 partial, 4 planned.
The fast tier's closing line names what it did not run — every falsification, clang-tidy, the deploy
contract and upgrade, the security scan and sandbox isolation — and `bun run gate:all` is the command that
runs them. A reader comparing an older number here with the gate's line should trust the gate, and
`bun run check:doc-counts` refuses this paragraph when the registry's counts and the quoted ones disagree.

### The proposal's claims, reconciled

Clause three of the objective asks the proposal to catch up with the build claim by claim. The six claims
the objective names are reconciled below: each names the section and line in
`../cms-learn-doc/sections/CMSLEARN-proposal/`, one outcome, and the code or gate that proves it. No claim
was softened: absent means the proposal never named it, and rewritten means the sentence now says what the
build does.

| # | Claim | Where | Outcome | Evidence |
|---|---|---|---|---|
| 1 | Progress tracking and learning paths are shown to a learner | `methodology.typ:493`, `scope.typ:15`, `benefits.typ:15` | **implemented** | `services/api/src/progress_view.cpp`, `services/api/src/progress_routes.cpp`, `services/api/src/page_routes.cpp` (`register_progress_route`, `register_level_route`), `services/bank/legacy/src/next_task.cpp`; gates `api/tests/progress_route_e2e.sh` and the next-task `[live]` cases in `bank/tests/serve_test.cpp`; FEATURES F-039 and F-041 are shipped |
| 2 | A syllabus gap view | none | **absent** | no section or line names a syllabus-gap screen; the only gap mentions are the research gap (`intro.typ:13`, `intro.typ:15`) and the topic-coverage metric (`analysis.typ:57`) |
| 3 | The formal prover is Dafny with Z3 | `objectives.typ:12`, `methodology.typ:63`, `:238`, `:289`, `:304`, `:351`, `:450`, `related_works.typ:31`, `timeline.typ:42` | **rewritten** | the build proves with Rocq 9.3: `generator/src/proof.cpp` writes the proof, `generator/src/prover_process.cpp` checks it, and `generator/src/certify.cpp` records the proof or states that none was established |
| 4 | The model split is a registered record per goal | `methodology.typ:380`, `:382`, `budget.typ:20` | **rewritten** | the registry exists (`db/schema/model.sql`, the models page in `services/api/src/admin_routes.cpp`, `generator/src/model.cpp` reading one enabled default of name/base_url/protocol/model_id/sealed_key); per-role Drafter/Brute-Force selection is not built |
| 5 | The input validator is `validate_generated` | `objectives.typ:12` (item 3), `methodology.typ:66`, `:120`, `:240`, `:351`, `:460`, `analysis.typ:41` | **rewritten** | ADR 0061: the generated testlib validator (role `validator` in `db/schema/generation.sql`) and the certifier's `VALIDATOR` check (`generator/src/certify_checks.cpp:25`) that accepts every generated case and refuses each mutation |
| 6 | The verdict vocabulary is CMS's nine kinds | `scope.typ:16`, `objectives.typ:14`, `benefits.typ:16`, `methodology.typ:485`, `analysis.typ:54`, `timeline.typ:56` | **rewritten** | `db/schema/types.sql` declares six values (`ok`, `wrong_answer`, `wrong_format`, `partially_correct`, `failed`, `check_failed`); `services/judge/legacy/src/run.cpp` (`database_verdict`) collapses compile, runtime and limit outcomes into `failed`, so the proposal now says six |

## E1 — one schema source, one stack, one upgrade command

**Deliverable:** the schema, the container stack and the running version each derive from one file,
and an operator upgrades with one command.

| Step | Work | Gate | Falsification |
|---|---|---|---|
| E1.1 | ADR 0004 and this plan | review | — |
| E1.2 | `db/schema/` — authority, audit, settings (content tables follow in E4) — linked by `main.sql`, rendered by `pgschema plan` into `deploy/plan/0001_init.sql` + `.json`, executed by `tools/apply-plan.sh` | `check:schema` | hand-edit a rendered plan, or edit it and reseal `CHECKSUMS`; the wrapper and the gate must refuse it |
| E1.3 | `release.toml` (version, per-image digest) and `tools/render-stack.ts` rendering `deploy/docker-compose.yml` | `check:stack` | change one digest; the committed compose must stop matching |
| E1.4 | `make upgrade`: pull by digest, one-shot `schema` container running `pgschema apply --plan`, `up -d --wait`, `/healthz` smoke, previous release kept for rollback | `check:upgrade` (dry run) | plant a failing healthcheck; the command must stop before switching |
| E1.5 | `tools/render-plan.sh` renders `deploy/plan/0001_init.{sql,json}` and `CHECKSUMS` from `db/schema/main.sql` through the same `pgschema plan` call the gate makes; the plan is generated, never hand-tended | `check:schema` — a fresh render is compared with the committed plan, and apply leaves no residual change | append a line to a rendered plan (and reseal `CHECKSUMS`); the fresh render must still catch it |

## E2 — api skeleton

**Deliverable:** a service that starts, reports health, serves metrics, and exposes the admin socket.

| Step | Work | Gate | Falsification |
|---|---|---|---|
| E2.0 | `db/`: sqlpp23 table headers rendered by `tools/render-tables.sh` from `information_schema.columns` on a scratch cluster, and a CRTP connector over `drogon::orm::DbClient` — `_select` and `_execute` only, so insert/update/prepare stay compile-time absences until E3 needs them | `check:db` — the committed header equals what the schema renders, compared table by table and column by column | delete a column struct; the gate names the column and the line. Shift the placeholder numbering in `context::bind`; the serialization test names the wrong position |
| E2.1 | CMake workspace, `api/` target, Drogon app reading only the host file, multi-stage `api/Dockerfile` | `cmake --build` clean under `-Wall -Wextra -Werror` | remove a required host fact; startup must fail loudly rather than default |
| E2.2 | settings snapshot service (atomic pointer, NOTIFY listener, 30 s version check), `/healthz`, `/metrics` | `check:settings` | declare a setting in code that is absent from `db/schema/` and prove the gate fails |
| E2.3 | the admin channel: a Unix socket speaking one JSON object per line, mode 0600, every accept checked with `SO_PEERCRED`; Drogon serves TCP only, so the listener is ours | `api_settings_e2e` asserts the socket is bound, is 0600, answers `ping`, and that the public listener carries no admin route | send an admin request to the public listener; it must 404 |
| E2.4 | `tools/check-live.sh` starts a scratch cluster, applies `deploy/postgres/roles.sql`, plans one template database, gives each `[live]` binary a copy (generator suites from `cms_generator`'s migrated schema), exports `CMSLEAN_TEST_DSN`, runs exactly the cases tagged `[live]` plus the 12 Wave 7 service suites (each on a fresh copy of its migrated service database), and tears the cluster down | `check:live` — the tag selects cases, every selected case and service suite runs, and a skipped or empty selection fails | a `[live]`-tagged defect that the tag no longer selects; the gate must report it rather than pass on an empty selection |

What E2.0 does **not** prove, stated so it is not assumed later:

- `sqlpp23` has no tag for `uuid`, `timestamptz`, `inet`, `jsonb` or any of the six enum types, so those
  columns are carried as `text` or `timestamp`. A passing round trip proves the text survived, not that
  the type is faithful.
- The round trip writes and reads values. It does not exercise a `CHECK`, a foreign key, a partial index,
  a trigger, row-level security or the grant matrix.
- The connector is synchronous because sqlpp23's `_select` is. Whether a caller on an event-loop thread
  must hop to a worker is E2.2's concern, and nothing here measures it.
- `aws-sdk-cpp`, `inja`, `spdlog`, `libsodium` and `simdjson` are declared dependencies that no source
  file includes yet.

## E3 — identity and authority

**Deliverable:** accounts reach `active` through the documented state machine, and `cmsctl` acts only
through the core.

| Step | Work | Gate | Falsification |
|---|---|---|---|
| E3.1 | signup, domain allowlist, verification, approval, sessions, audit rows in the same transaction | auth integration tests | attempt a session for a system principal; the database must reject it |
| E3.2 | capability bitmask and `authorize()` in the service layer, no wildcard | capability tests | grant a capability name that does not exist in code; it must be denied |
| E3.3 | `cmsctl`: plan, apply, time-boxed elevation, two-person for irreversible operations, no database dependency | CLI contract tests | add `sqlx` to the crate; the build gate must fail on the dependency rule |
| E3.4 | bootstrap as one transaction, `bootstrap.completed` audit row, no empty-database branch | seed test on an empty database | re-run the seed on a populated database; it must refuse |

## E4 — content and serving

**Deliverable:** the bank lives in Postgres, is seeded from the image, and a student is served an
unseen task by one indexed query.

| Step | Work | Gate | Falsification |
|---|---|---|---|
| E4.1 | content tables, idempotent seeder keyed by content hash, content gate runnable against the database | `check:content:db` | seed twice; no duplicate rows and no version bump |
| E4.2 | curriculum read as data, with no branch on a track name | curriculum tests | add a third track to the data; no code change needed |
| E4.3 | unseen-task query with a stage-topic set and one band widening; index on `progress(account_id, task_id, task_version)` | query-plan assertion | drop the index; the gate must report a sequential scan |
| E4.4 | task visibility as one encoded principal column (`task_visibility`, ADR 0010): the serving query filters by the request's audience, a task with no row is served only with `content:read`, and a learner-created task carries the everyone row | `check:visibility` — the real serving query hides a task visible to nobody and serves a granted one | drop the visibility predicate from `services/bank/legacy/src/next_task.cpp`; the gate must serve the hidden task, i.e. go red |

## E5 — judge

**Deliverable:** a submission becomes a verdict, under limits, with no network.

| Step | Work | Gate | Falsification |
|---|---|---|---|
| E5.1 | testlib 0.9.41 checkers and the isolate v2.7 invocation contract | checker contract tests | feed a checker a malformed verdict; it must report failure, not pass |
| E5.2 | C++ supervisor: spawn, limits, output caps, `SIGKILL` escalation, cgroup teardown | supervisor tests under a fork bomb | remove the escalation timer; the fork-bomb test must hang or leak a cgroup |
| E5.3 | shared verifier writing `tests/manifest.json`, used by both CI and the judge | `check:verify` + falsify | swap in a wrong reference; verification must fail |
| E5.4 | judge run path: claim a submission (lease), compile, run each case through `run_sandboxed`, read the checker's verdict, write one `submissions` row | `check:cpp` — a claimed submission is compiled, run, checked and written back as one verdict | a wrong answer that is written as `accepted`; the gate must catch it |

## E6 — web

**Deliverable:** a student and an admin can both use the site with no Node process in production.

| Step | Work | Gate | Falsification |
|---|---|---|---|
| E6.1 | Inja layout, TH/EN, `tokens.css` mapped through the Tailwind theme layer | render snapshot tests | remove a TH label from content; the page must fall back, not render empty |
| E6.2 | task view with the CodeMirror island, submit, verdict polling | end-to-end test against a real submission | disable the island; the form must still submit a plain textarea |
| E6.3 | schema-generated settings forms with plan and apply, tier enforced in the UI and in the service | admin form tests | render a `secret` setting; no read-back path may expose the value |
| E6.4 | authenticated task page and verdict fragment: an approved session is required (no session or an unapproved account is 303 to `/signin`), `content:read` reveals a hidden task, the published version is the one the submission write targets, unknown/draft/hidden share one 404, and `/tasks/{id}/verdict` answers the polling fragment | `api_task_route_e2e` (plus the task-page and verdict-fragment unit cases) | request a task with no session; it must redirect, and a hidden task must 404 without `content:read` — a 200 for either is the defect |
| E6.5 | editor island: `web/island/editor.ts` is bundled by `tools/build-island.ts` into `web/public/island.js` with its licence, the page loads it outside the form, and the textarea posts when it never loads | `check:island` — the fallback markup is intact and the committed bundle is what the source builds | edit the island source without rebuilding; the gate must refuse the stale bundle |

## E7 — generation pipeline

**Deliverable:** a draft becomes published only through machine evidence.

| Step | Work | Gate | Falsification |
|---|---|---|---|
| E7.1 | draft generation writing the same file shape the seeder consumes | generation tests | generate a task with a missing field; the content gate must reject it |
| E7.2 | promotion: verify, then publish, artifact stored content-addressed | `check:publish` | attempt publish with pending verification; it must be refused |

## E8 — continuous integration

**Deliverable:** every gate runs in a job that can fail, in two tiers: the fast set on a change, the full
proof nightly.

The split exists because the full proof costs hours, not minutes. The falsification harness alone measured
3374 s on a reused staged tree (4162 s when that tree had to be staged and built), and `check:cpp` — the
build, 130 cases and the clang-tidy pass — measured 1513 s. Running either on every push makes a change wait
tens of minutes for a defect the nightly run still catches; the fast set is what a change must pass, and the
split does not reduce the full set.

| Step | Work | Gate | Falsification |
|---|---|---|---|
| E8.1 | two named commands: `bun run gate:fast` (schema, content, build, unit, live and end-to-end cases, and the fast gates) and `bun run gate:all` (the same plus every falsification, the clang-tidy analysis, the deployment gate, the security scan, the control client and isolation). The fast tier ends with one line naming what it did not run; on this machine it took 493 s (8.2 min, build tree warm) | both exit zero; the fast tier's line names the proof it skipped | remove a gate from `gate:all` and the full tier stops running it — no gate detects that yet |
| E8.2 | `.github/workflows/ci.yml`: `content`, `references`, `deployment-files`, `security`, `gates`, `cpp-fast` and `cpp-full` jobs. Every push runs the fast tier; the full tier runs nightly (daily 02:17 UTC, `schedule`) and on demand (`workflow_dispatch`) | `yq` parses the file and every `bun run` it names resolves to a `package.json` script | — no falsifier: a gate removed from the full tier is not detected by any gate today |

## Decisions that shaped this plan

| Decision | Chosen | Evidence |
|---|---|---|
| Schema generator | pgschema 1.13.4, Apache-2.0, pinned binary verified by SHA-256 | `.agents/memos/2026-10-29-decisions.md` |
| Plan database | a second database in the same cluster, named by `--plan-*` | no embedded Postgres download at runtime |
| Frontend | server-rendered HTML: Inja over Drogon, htmx for fragments | MDN: WebAssembly cannot reach the DOM; five C++ candidates measured |
| CSS | Tailwind 4.3.3 + daisyUI 5.7.50, build time only | generated output only carries used classes |

## Standing rules

- One commit per step, `WIP:` until the step is finished; the finishing commit drops the prefix.
- No host-side scripting and no host environment variable beyond the four bootstrap facts. Production
  is containers, pinned by digest.
- Every gate has a falsification case in `tools/falsify/cases/*.ts`.
- A step delivered in a different shape than agreed is a broken finding, reported as such.
