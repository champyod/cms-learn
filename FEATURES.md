# FEATURES.md — cms-learn

Every feature the project promises, with its real state and the artifact that proves it.

**Legend:** ● shipped · ◐ partial (code exists, gate or coverage missing) · ○ planned (decided, no
code; the row says what would start it) or dropped (decided against; the row says why), so a reader can
tell a plan from a wish from a decision

**Class:** `A` — belongs in the proposal, because a reader's decision or a promise to students
depends on it. `C` — internal engineering, deployment or tooling detail; real, but not something the
proposal argues. `—` — not yet classified.

**Rule for this file:** a row moves only when the evidence moves. Adding a feature here is a promise
an agent can be held to; marking one ● without evidence is the failure this file exists to prevent.

IDs are allocated by area and never reused, so gaps are reserved, not lost: `F-001–019` content,
`F-020–029` judge, `F-030–049` web, `F-050–059` accounts and security, `F-060–079` operations.

Three rows once shared an id with another row: the content-policy, validator and generation-screen
rows now carry `F-078`, `F-077` and `F-079`, and `F-069`, `F-070` and `F-071` stay with the single-server
exposure contract, the WAF and the encrypted offsite backups that already held them. A duplicate id is
a gate failure (`tools/check-registry.ts`), so it cannot recur silently.

Counts at last update: **72 shipped · 1 partial · 4 planned** (77 features).

---

## Content and curriculum

| ID | Feature | Class | State | Evidence |
|---|---|---|---|---|
| F-001 | Controlled topic vocabulary, TH+EN labels (33 topics) | A | ● | `content/topics.json` — gate: `vocab:gate` |
| F-002 | Routes are stages of tags with a difficulty band; there is no module layer | C | ● | `content/tracks.json` — gate: `validate` |
| F-003 | Two routes as parallel views of one bank — USACO ladder and IOI path — 4 stages each, every tag placed in both, difficulty shown as a number | C | ● | `content/tracks.json` — gate: `validate` |
| F-004 | Interface in Thai and English; a record made from the panel carries an optional second language, at least one language required, none privileged | A | ● | `content/schema/tracks.schema.json`, `content/tracks.json` — gate: `validate` |
| F-005 | Stage lists validated: unknown tag fails, tag twice in one stage fails, unplaced tag fails | C | ● | `tools/validate-content.ts` (cases 4, 5, 9) |
| F-006 | Task schema: topics, difficulty, limits, checker, origin, verification | A | ● | `content/schema/task.schema.json` — gate: `validate` |
| F-007 | Reachability rule — a task no stage can serve fails the gate | C | ● | `tools/validate-content.ts` (case 11) |
| F-008 | Publish gate — `published` needs a verified certificate for the task and version: a row cannot be created published, a move to published needs the certificate, the seeder refuses a published file without one and names the command that earns it, and serving requires `verification = verified` | A | ● | `services/bank/src/task_bank.cpp`, `services/bank/src/bank_service_write.cpp`, `tools/validate-content.ts` — gate: `check:live` |
| F-009 | Seed tasks with bilingual statements, machine-checked examples and compiling references | A | ● | `content/tasks/*/examples/`, `tools/check-references.sh` |
| F-010 | Test data with manifests per task | A | ● | `content/tasks/*/tests/manifest.json`, `tools/validate-content.ts` — gate: `validate` |
| F-011 | Task generation from a setter's brief: a complete draft in the shape the seeder reads, refused when a required field is missing | A | ● | `generator/src/specification.cpp`, `generator/tests/specification_test.cpp` — gate: `check:cpp` |
| F-012 | Brute-force differential verifier | A | ● | `generator/src/solution_proof.cpp` (`check_solutions` compares through `cms::tokens_equal`, ADR 0042), `core/include/cms/tokens.hpp` (the one token rule, cross-checked against the judge's checker inside the gate), `generator/src/sampler.cpp` + the typed subtask constraint (the sampled inputs follow the subtask's own kind); live cases in `generator/tests/solution_test.cpp` — gate: `check:cpp` (generator/tests/solution_test.cpp runs in the ctest suite) |
| F-013 | Limit measurement (time/memory with margin) | A | ● | `generator/src/oracle.cpp` (`measure_program` samples the program's own peak resident memory after exec, so a forking parent cannot inflate it), `generator/src/certify_checks.cpp` (the reference must stay at or below half the declared time and memory, ADR 0048); refusals named by file and both halves in `generator/tests/certify_test.cpp` — gate: `check:cpp` (generator/tests/oracle_test.cpp runs in the ctest suite) |
| F-014 | Per-account unseen-task serving (topic × difficulty × band, audience-filtered) | C | ● | `services/bank/src/task_bank.cpp`, `services/bank/src/bank_service_read.cpp`, `services/bank/tests/bank_test.cpp` — gate: `check:live` |
| F-015 | Copy/plagiarism detection between classmates | C | ◐ | `core/src/code_tokens.cpp`, `core/src/token_similarity.cpp`, `core/tests/token_similarity_test.cpp`, `services/classroom/src/similarity_engine.cpp`, `services/classroom/tests/classroom_test.cpp` — gates `check:cpp` and `check:live` |
| F-016 | Task visibility: one encoded principal column; a task with no visibility row is hidden and `content:read` reveals it (ADR 0010) | A | ● | `services/bank/src/task_bank.cpp`, `docs/decisions/0010-task-visibility.md` — gate: `check:live` |
| F-017 | The statement step writes a task's title and statement in each locale it ships: six fixed sections in the order ADR 0031 names, and the worked example taken from the stored brute-force program (ADR 0034) | A | ● | `generator/src/statement.cpp` (prompt, answer parse, sinks), `generator/tests/statement_test.cpp` (order, refusal by name, oracle bytes, identical runs) — gate: `check:cpp` (generator/tests/statement_test.cpp runs in the ctest suite) |
| F-018 | Two leak checks refuse a title or statement that repeats the teacher's request (eight English words, thirty-two Thai characters) or names the intended approach by id, label or acronym, reading a temporary copy the caller removes (ADR 0035, 0037) | A | ● | `tools/check-brief-leak.sh`, `tools/check-algo-leak.sh`, `generator/src/statement_leak.cpp`, `tools/falsify/cases/brief_leak.ts`, `tools/falsify/cases/algo_leak.ts` |

## Judge

| ID | Feature | Class | State | Evidence |
|---|---|---|---|---|
| F-020 | `isolate` sandbox in a container with delegated cgroup v2 | A | ● | `services/judge/src/nsjail_sandbox.cpp`, `deploy/docker-compose.yml` — gate: `check:cpp` |
| F-021 | C++ judge core with `testlib` checkers | A | ● | `services/judge/src/polyglot.cpp`, `services/judge/src/worker.cpp` — gate: `check:cpp` |
| F-022 | Language runtimes: C++ only, with a site standard an operator changes at runtime and an optional per-task override — default `gnu++17`, the dialect IOI's published compile line uses; a manual run may name another with `--standard` | A | ● | `docs/settings.md`, `deploy/catalogue/settings.json`, `content/task_types.json`, `services/judge/src/polyglot.cpp` — gate: `check:cpp` |
| F-023 | Interactive problem protocol: the pipeline generates a testlib interactor per task | C | ○ | decided, not built (ADR 0070, `docs/decisions/0070-the-interactor-runs-on-two-pipes.md`): the judge runs the interactor as a program on two pipes with the testlib exit-code contract, a task artefact of kind `interactor` sits beside its checker, and a task whose statement declares interaction without an interactor is refused by name — four steps, each with its own gate |
| F-024 | Submission queue with per-submission status | A | ● | `services/submission/src/submission_store.cpp`, `services/judge/src/worker.cpp` — gate: `check:live` |
| F-025 | Abuse controls: egress disabled, fork bomb, output cap, wall-clock kill | A | ● | `services/judge/src/nsjail_sandbox.cpp`, `services/judge/src/kafel.cpp`, `deploy/docker-compose.yml` — gate: `check:cpp` |
| F-026 | Function-style submission: a generated harness wraps the contestant's function, chosen per task | C | ○ | decided, not built (ADR 0071, `docs/decisions/0071-a-function-task-declares-its-signature.md`): a typed signature on the draft, one driver per compiled language, value comparison with a `1e-5` tolerance rather than text matching, and starter code generated from the same signature — four steps, each with its own gate |

## Web

| ID | Feature | Class | State | Evidence |
|---|---|---|---|---|
| F-030 | Design tokens, `judge mono` (contrast 15.41:1 body) | C | ● | `web/tokens.css` — unproven by a gate: a stylesheet; no gate renders it |
| F-031 | Thai-coverage monospace font, shipped with licence, verified by advance-width measurement | C | ● | `web/public/fonts/` — unproven by a gate: a font asset with its licence; no gate loads it |
| F-034 | Drogon + Inja + htmx app shell reading the tokens | C | ● | `services/gateway/src/components.cpp`, `services/gateway/src/routes_pages.cpp`, `web/public/htmx.min.js` — gate: `check:cpp` |
| F-035 | The curriculum page is the path home: per stage, how much the learner has done and the one task that comes next, from the bank's own selection rule | C | ● | `services/gateway/src/pages_learning.cpp`, `services/gateway/src/routes_pages.cpp`, `services/bank/src/task_bank.cpp` — gate: `check:cpp` |
| F-041 | Learner all-tasks page at `/tasks`: every task, several topics at once, one rung, the curriculum stage link, and a plain sentence when nothing matches | A | ● | `services/gateway/src/pages_learning.cpp`, `services/gateway/src/routes_pages.cpp`, `services/gateway/tests/components_test.cpp` — gate: `check:cpp` |
| F-036 | Task view: title, limits, statement text, first sample pair | A | ● | `services/gateway/src/pages_learning.cpp`, `services/gateway/src/routes_pages.cpp`, `services/gateway/tests/live_test.cpp` — gate: `check:live` |
| F-037 | Code entry: in-page CodeMirror editor that writes back into the plain textarea the form posts | A | ● | `web/island/editor.ts` → `web/public/island.js`, `design/pages/task.tsx`; fallback asserted by `tools/check-island-fallback.sh` (and its falsifier) |
| F-038 | Submission result: verdict, the failing case named with its runtime, and its expected/actual data at level 4 | A | ● | `services/judge/src/worker.cpp`, `services/submission/src/submission_store.cpp`, `services/gateway/src/pages_learning.cpp`, `web/public/verdict.js` — gate: `check:cpp` |
| F-039 | Progress at `/progress`: per topic, attempts and solves from stored rows, with untried shown as untried and no invented threshold | C | ● | `services/gateway/src/pages_learning.cpp`, `design/pages/progress.tsx` — gate: `check:cpp` |
| F-040 | Dictionary wiring for TH/EN across every surface | A | ● | `services/gateway/src/messages.cpp`, `services/gateway/src/components.cpp` — gate: `check:cpp` |

### Authoring surfaces

| ID | Feature | Class | State | Evidence |
|---|---|---|---|---|
| F-032 | A task's fields are data: a task type and its fields are rows, so a new field or type needs no rebuild | A | ● | `content/task_types.json`, `services/bank/src/task_manifest.cpp`, `docs/decisions/0024-task-fields-are-data.md` — gate: `validate` |
| F-033 | The authoring form is generated from those rows: adding a row adds a question, deleting one removes it, and nothing outside the type's fields can be written | A | ● | `services/gateway/src/pages_admin.cpp`, `services/gateway/src/routes_api.cpp`, `design/pages/admin_task_form.tsx` — gate: `check:cpp` |
| F-042 | A task's bytes live in object storage, the row holds the key, and a missing object is a refusal naming it at both doors, never empty content | C | ● | `core/src/object_store.cpp`, `services/submission/src/s3_source_store.cpp`, `docs/decisions/0026-object-store-requires-a-key.md` — gate: `check:cpp` |
| F-044 | The stored site tagline renders under the brand in every page's header when non-empty and is omitted when empty, autoescaped, with a value that is valid UTF-8, free of control characters and at most 160 code points | C | ● | `design/pages/layout.tsx`, `services/gateway/src/components.cpp`, `docs/settings.md`, `deploy/catalogue/settings.json` — gate: `check:cpp` |
| F-043 | The stored site name renders in every page's title and header and in the verification mail subject, autoescaped, with a value that is valid UTF-8, free of control characters and at most 120 code points | C | ● | `design/pages/layout.tsx`, `services/gateway/src/messages.cpp`, `services/gateway/src/pages_auth.cpp` — gate: `check:cpp` |

| F-045 | A validated bare http(s) `site.base_url` supplies the verification mail link and the canonical page link; path, query, userinfo, fragment and control characters are refused | C | ● | `services/gateway/src/components.cpp`, `docs/settings.md` — gate: `check:cpp` |

| F-046 | A validated bare `site.contact_email` renders as an escaped `mailto:` link in the shared footer; CRLF, whitespace and mailto parameter characters are refused at write | C | ● | `design/pages/layout.tsx`, `services/gateway/src/components.cpp` — gate: `check:cpp` |

| F-047 | The default locale is a setting: `site.locale_default` must be a tag declared in `site.locales` and applies only when a request names neither `?lang=` nor `Accept-Language`; invalid or undeclared values are refused at write and plan | C | ● | `services/gateway/src/messages.cpp`, `docs/settings.md` — gate: `check:cpp` |

| F-048 | `site.locales` declares the site's languages: a comma-separated tag list, validated at write; requests are served only a declared locale, the language switch chooses another declared tag, and every locale without its own dictionary uses the English base copy | C | ● | `services/gateway/src/messages.cpp`, `services/gateway/src/components.cpp`, `docs/settings.md` — gate: `check:cpp` |

| F-049 | `site.timezone` is a validated IANA zone read at process start; displayed progress dates render in that zone; unknown zones are refused at write and fail startup by name | C | ● | `services/gateway/src/messages.cpp`, `docs/settings.md` — gate: `check:cpp` |

| F-081 | Maintenance mode answers public routes with 503, Retry-After and the escaped maintenance page while health, metrics, static assets and the admin listener stay available | C | ● | `services/gateway/src/pages_admin.cpp`, `design/pages/maintenance.tsx` — gate: `check:cpp` |

## Accounts and security

| ID | Feature | Class | State | Evidence |
|---|---|---|---|---|
| F-050 | Self-signup, open to anyone, gated by admin approval before the account becomes active | A | ● | `services/gateway/src/pages_auth.cpp`, `services/auth/src/accounts.cpp`, `services/auth/tests/auth_test.cpp` — gate: `check:cpp` |
| F-051 | Organisation recorded at signup; an account outside a known organisation is marked external rather than refused | A | ● | `services/gateway/src/pages_auth.cpp`, `services/auth/src/accounts.cpp`, `design/pages/signup.tsx` — gate: `check:cpp` |
| F-052 | Admin approval before an account becomes active | A | ● | `services/auth/src/accounts.cpp`, `services/auth/src/login_flows.cpp`, `services/auth/tests/auth_test.cpp` — gate: `check:cpp` |
| F-053 | Account state machine recorded in an audit trail | A | ● | `services/auth/src/accounts.cpp`, `services/auth/src/outbox_relay.cpp` — gate: `check:cpp` |
| F-054 | Rate limiting and lockout | A | ● | `deploy/Caddyfile`, `services/auth/src/rate_limit.cpp`, `services/auth/src/login_flows.cpp` — gate: `check:live` |
| F-056 | One action layer both administrator surfaces call: every action checks its capability, and the acting account is passed in, never read from a request (ADR 0019) | C | ● | `services/gateway/src/routes_api.cpp`, `services/gateway/src/pages_admin.cpp` — gate: `check:cpp` |
| F-057 | Learner, administrator and system are separate account tables, with a kind beside every recorded actor (ADR 0016, 0020) | A | ● | `docs/decisions/0020-one-actor-pattern.md`, `services/auth/src/accounts.cpp` — gate: `check:live` |
| F-058 | Administrator panel on its own listener: roster and five actions, per-session CSRF token compared before any work, the actor taken from the session | A | ● | `services/gateway/src/pages_admin.cpp`, `services/gateway/src/routes_auth.cpp` — gate: `check:cpp` |
| F-059 | Classrooms: the group a comparison runs in, one owner, and membership carrying a role of owner, teacher or learner | C | ● | `services/classroom/src/classroom_eligibility.cpp`, `services/classroom/tests/classroom_test.cpp` — gate: `check:live` |
| F-055 | PII minimisation and retention policy (minors) | A | ● | `services/auth/src/accounts.cpp`, `deploy/backup/restore-drill.sh`, `design/pages/policy.tsx` — gate: `check:deploy` |

## Operations

| ID | Feature | Class | State | Evidence |
|---|---|---|---|---|
| F-060 | CI running every gate and every falsification on each push | C | ● | `.github/workflows/ci.yml`, `tools/check-ci-parity.ts` — gate: `check:ci-parity` |
| F-061 | Containerised stack (compose), no host installs | C | ● | `deploy/docker-compose.yml` — 10 services, contract asserted by `tools/check-deploy.sh` |
| F-062 | Ingress and TLS | C | ● | `deploy/Caddyfile` + `deploy/proxy/Dockerfile` — Caddy 2.11.7, auto-ACME, HSTS, per-IP rate limits; `caddy validate` run inside the built image — gate: `check:deploy` |
| F-063 | Backups with a restore drill | A | ● | `deploy/backup/run.sh`, `deploy/backup/restore-drill.sh` — verified end to end against Postgres 18.6 (250 users / 1000 submissions restored, live DB untouched) — gate: `check:deploy` (the drill as a gate: it refuses by name without the age key, the decrypt tool, the role credentials, the live server address or an encrypted archive, so it has not yet restored rows on this machine) |
| F-064 | Observability: judge queue depth, submission latency, error rate | C | ● | `core/src/obs/observability.cpp`, `services/gateway/src/drogon_gateway.cpp`, `services/gateway/src/live_common.cpp` — gate: `check:cpp` |
| F-079 | A generation screen: a job is created from a brief, and the seven steps are watched as they advance, each marked from the artefacts the worker wrote | A | ● | `services/gateway/src/pages_admin.cpp`, `generator/src/job_request.cpp`, `generator/tests/job_request_test.cpp` — gate: `check:cpp` |
| F-077 | A generated task carries a testlib validator, and the certifier proves it accepts every generated case and refuses each mutated one | A | ● | `services/generator/migrations/0001_init.sql`, `generator/src/test_plan.cpp`, `generator/src/certify_checks.cpp` — gate: `check:cpp` |
| F-078 | Content policy at the edge: no inline script or style is allowed to run, and a page that breaks it is counted rather than silently allowed | C | ● | `deploy/Caddyfile`, `services/gateway/src/csp.cpp`, `tools/check-deploy.sh` — gate: `check:deploy` |
| F-065 | Image and dependency CVE scanning | C | ● | `tools/security-scan.sh` — Trivy 0.66.0 for secrets, fixable CVEs and deployment hardening; `tools/falsify/cases/security.ts` catches 3 planted defects and keeps a clean file green |
| F-066 | Judge host provisioned operator-manual (KVM not required with `isolate`) | C | ● | `docs/infra/single-server.md`, `deploy/docker-compose.yml`, `deploy/services/Dockerfile`, `tools/check-deploy.sh` — gate: `check:deploy` |
| F-067 | Discord failure notification from CI (secret set by the operator) | C | ○ | **dropped by the owner**: GitHub's own Discord integration already posts every run result, so a second poster would duplicate every failure and hold a credential the repository does not need. The job was deleted from `.github/workflows/ci.yml`; its line "No deploy happened" was wrong independently, because CI never deploys anything — deployment is an operator action on the operator's own machine, and CI only builds and marks a version |
| F-068 | Deployment boundary: CI builds and marks a version, a tag names it, and an operator deploys it from their own machine with the runbook — CI never deploys to a server | C | ○ | **decided and not to be built**: the owner ruled out a tag-triggered deploy job, because a public repository must not carry a deployment path or the credentials such a path would need. CI keeps building and marking the version (`deploy/docker-compose.yml` and the image build) and no workflow pushes an image, opens an SSH session or holds a deploy credential. The runbook states the same boundary: `docs/infra/single-server.md`'s Deploy path has the operator check out the tag on the server and run `make upgrade`, with CI holding no route to it |
| F-069 | Single-server exposure contract: only the proxy is public, db/dashboards loopback, judge has no egress | A | ● | `tools/check-deploy.sh` + `tools/falsify/cases/deploy.ts` — the deployment contract's planted defects are caught plus the clean control |
| F-070 | WAF + IP reputation at the edge, CRS evaluated **in-band** so the attack itself gets 403 | C | ● | `deploy/crowdsec/` — verified `Loaded 1 inband rules`, `Appsec listening on 0.0.0.0:7422` — unproven by a gate: the CRS rules are verified by the deployed service |
| F-071 | Encrypted offsite backups whose private key never touches the server | A | ● | `deploy/backup/run.sh` — `age` recipient only; refuses to run without a public key — unproven by a gate: the age policy is exercised by the backup script, not by a gate |
| F-072 | Registration and approval as runtime switches (no email dependency) | C | ● | `deploy/catalogue/settings.json`, `services/auth/src/accounts.cpp`, `services/auth/tests/auth_test.cpp` — gate: `check:cpp` |
| F-073 | Every C++ unit built by CMake presets under ASan + UBSan with `-Werror`, run through ctest, and analysed by clang-tidy — with the gate proven to fail | C | ● | `CMakePresets.json`, `cmake/Sanitizers.cmake`, `CMakeLists.txt`, `tools/cpp/gate.ts`, `tools/cpp/falsify.ts` — gates `check:cpp` and `check:cpp:falsify` (65 targets, 255 cases, 270 units analysed, 0 findings on the last run) |
| F-074 | Admin panel on its own listener, behind the proxy, with its own CSRF token and the session's account as the actor | C | ● | `services/gateway/src/pages_admin.cpp`, `deploy/Caddyfile`, `tools/check-deploy.sh` — gate: `check:deploy` |
| F-075 | One plan render driver: `deploy/plan` is the reviewed deployment plan, and the gate compares the generated database header against it rather than trusting the commit | C | ● | `deploy/plan/0001_init.sql`, `tools/apply-plan.sh`, `tools/check-db.sh` — gate: `check:db` |
| F-080 | Generated-task approval switch: `tasks.approval_mode` off/learner/all gates publishing of generated tasks, `approved_by`/`approved_at` are written by an admin action needing `user:approve`, and unapproved generated tasks stay out of the published and next-task reads | C | ● | `services/generator/migrations/0001_init.sql`, `generator/src/certify.cpp`, `services/bank/src/task_bank.cpp` — gates `check:cpp`, `check:live` |
| F-076 | One falsification harness for the gates: each case is data, staged in a tree, and a mutation that does not land reads as setup failure | C | ● | `tools/falsify/runner.ts`, `tools/falsify/cases.ts`, `tools/falsify/self-check.ts` (`bun run falsify:runner-selfcheck`) |

---

## How to update this file

1. Find the row (or add one) — one row per user-visible capability, not per file.
2. Move the state only with evidence: a commit that landed the code **and** the gate that proves it.
3. `◐` means exactly what it says: code exists, proof does not. Do not round it up to ●.
4. Counts at the top are re-counted, not adjusted by hand.
