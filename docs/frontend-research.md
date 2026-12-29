# Frontend research

Status: research only. This document takes no decision and ships no code; the owner decides from
it. Every claim cites the file, and where it matters the line, in this checkout as it stands on
2026-12-02. A page that is not in the tree is recorded under "What is not built" instead of being
described from memory.

## 1. The pages that exist today

Thirteen pages ship. `design/pages/` holds one source per page plus the shared shell `design/pages/layout.tsx`;
`services/api/templates/` holds thirteen ported templates; `design/render.tsx` is the registry the port
reads, and `tools/port-templates.ts` generates the templates. Routes are the ones registered in `services/api/src/page_routes.cpp`, `services/api/src/admin_routes.cpp`,
`services/api/src/auth_routes.cpp`, `services/api/src/main.cpp` and `services/api/src/verdict_routes.cpp`.

| # | Page | Route | Design source | Template | Role today | What it shows today |
|---|---|---|---|---|---|---|
| 1 | Home | `GET /` (`services/api/src/page_routes.cpp:247-291`) | `design/pages/home.tsx` | `services/api/templates/home.html` | public, learner | three tracks as stages with done/total and the next task, the level meter and the language switch |
| 2 | All tasks | `GET /tasks` (`services/api/src/page_routes.cpp:441`) | `design/pages/tasks.tsx` | `services/api/templates/tasks.html` | learner; administrator holding `content:read` | a stage/track, a difficulty band and topic chips as a GET filter, then a list linking each task (`services/api/src/page_routes.cpp:470-540`) |
| 3 | Task | `GET /tasks/{id}` (`services/api/src/page_routes.cpp:319`) | `design/pages/task.tsx` | `services/api/templates/task.html` | learner; administrator with `content:read` sees draft/hidden rows | title, limits, statement, one sample pair, the source textarea and editor island, the submit form, and the verdict panel fed by a stream |
| 4 | Progress | `GET /progress` (`services/api/src/progress_routes.cpp:26-30`) | `design/pages/progress.tsx` | `services/api/templates/progress.html` | learner only (`services/api/src/progress_routes.cpp:40-45`) | attempted and solved counts per topic, last dates, and the topic table |
| 5 | Settings | `GET /settings` (`services/api/src/page_routes.cpp:385`), `POST /settings` (`services/api/src/main.cpp:161-205`) | `design/pages/settings.tsx` | `services/api/templates/settings.html` | operator (`settings:read`; a write needs `settings:write`, a secret needs `settings:secret_write`, `services/api/src/main.cpp:180-190`) | the visible settings grouped by key prefix, a password field for a secret with no value, and a save button |
| 6 | Sign in | `GET/POST /signin` (`services/api/src/auth_routes.cpp:145,157`) | `design/pages/signin.tsx` | `services/api/templates/signin.html` | public | the credential form and three canned notices (`services/api/src/auth_view.cpp:60-78`) |
| 7 | Sign up | `GET/POST /signup` (`services/api/src/auth_routes.cpp:198,213`) | `design/pages/signup.tsx` | `services/api/templates/signup.html` | public | email, handle, school select, password; the retention sentence and its policy link (`services/api/src/auth_routes.cpp:96-102`) |
| 8 | Retention policy | `GET /policy` (`services/api/src/page_routes.cpp:293`) | `design/pages/policy.tsx` | `services/api/templates/policy.html` | public, guardian | one paragraph, the site's `site.retention_notice` (`services/api/src/web.cpp:398`) |
| 9 | Administrator panel | `GET /admin` (`services/api/src/admin_routes.cpp:791`) on the panel listener (`services/api/src/admin_routes.cpp:107`) | `design/pages/admin_home.tsx` | `services/api/templates/admin_home.html` | administrator (`user:read`, `services/api/src/admin_routes.cpp:169`) | the learner roster and five action forms with typed ids: create learner, create administrator, approve, revoke, issue a token, grant a role (`services/api/templates/admin_home.html`) |
| 10 | Authoring form | `GET/POST /admin/tasks/new` (`services/api/src/admin_routes.cpp:797`, POST parser `:820`) | `design/pages/admin_task_form.tsx` | `services/api/templates/admin_task_form.html` | administrator (`content:write`, `services/api/src/admin_routes.cpp:204`) | the task types, the selected type's fields, and a draft form |
| 11 | Generation | `GET/POST /admin/generate` (`services/api/src/admin_routes.cpp:822`, POST `:812`), `GET /admin/generate/{}/stream` (`:828`) | `design/pages/admin_generate.tsx` | `services/api/templates/admin_generate.html` | administrator (`generation:write`, `services/api/src/admin_routes.cpp:559`) | a brief form, the job list, and a live step stream (`web/public/generation.js`) |
| 12 | Model registry | `GET/POST /admin/models` (`services/api/src/admin_routes.cpp:834,840`) | `design/pages/admin_models.tsx` | `services/api/templates/admin_models.html` | administrator (`settings:read`, `:644`; write `:682`) | model records, add, enable/disable, make default; the sealed key is never shown (`services/api/src/admin_routes.cpp:501`) |
| 13 | Schools | `GET/POST /admin/orgs` (`services/api/src/admin_routes.cpp:846,852`) | `design/pages/admin_orgs.tsx` | `services/api/templates/admin_orgs.html` | administrator (`user:write`, `:718`) | the schools an administrator added, and a form adding one by name |

The shell every page shares is `design/pages/layout.tsx`: one stylesheet, the site name, three nav
links (`/`, `/tasks`, `/signin`), the level meter, and the language switch (`design/pages/layout.tsx:34-80`).
`design/pages/layout.tsx` is a layout, not a fourteenth page.

Surfaces that are not pages but are part of the frontend's edge: `GET /healthz`
(`services/api/src/main.cpp:76`), `GET /metrics` (`:100`), `POST /csp-report` (`:89`), `POST /tasks/{id}/submit`
(`:129`), `POST /level` (`services/api/src/page_routes.cpp:562`), `GET /verify` (`services/api/src/auth_routes.cpp:262`),
`GET /signout` (`:289`), the verdict fragment and its stream
(`services/api/src/verdict_routes.cpp:403,434`), the task field object reader
(`services/api/src/admin_routes.cpp:858`), and `/static/…` (`services/api/src/main.cpp:209`).

## 2. The interaction model today, and the real alternatives

Today every page is one full HTML render on request: one Inja environment with autoescape
(`services/api/src/web.cpp:405-425`), one template per page, no client router and no page that first draws
an empty shell and fetches its content. Forms POST to a route; the route answers with a redirect in
most places — the panel's generic actions redirect to `/admin` (`services/api/src/admin_routes.cpp:811-820`),
the settings write answers `/settings` (`services/api/src/main.cpp:200`), the submit answers the task page
(`services/api/src/main.cpp:154`) — and with a re-rendered page when the submission was refused (for
example a signup refusal, `services/api/src/auth_routes.cpp:222-227`).

Two pieces are live rather than rendered:

- the verdict panel on the task page: a server-sent stream at `GET /tasks/{id}/verdict/stream`
  (`services/api/src/verdict_routes.cpp:434`, one EventSource in `web/public/verdict.js`, the element and its
  URL in `services/api/templates/task.html`), with the stream closed after 20 s and at most two streams per
  session (`services/api/src/verdict_routes.cpp`);
- the generation job panel: `GET /admin/generate/{}/stream` (`services/api/src/admin_routes.cpp:828`,
  `web/public/generation.js`).

One piece is client-side but optional: the source editor island (`web/public/island.js`); the
textarea it replaces posts the same field, so the form works without it (`services/api/templates/task.html`,
and `tools/check-island-fallback.sh` proves the fallback).

The library htmx 4.0.0 is loaded by the shared shell on every page (`design/pages/layout.tsx:50`),
and no template carries an `hx-` attribute: a scan of all thirteen files under `services/api/templates/`
finds none. The one form without a form token is the task submit: its form posts `source` and
nothing else (`services/api/templates/task.html`), while the route checks only the session and the field
(`services/api/src/main.cpp:129-155`); every panel form carries `csrf_token` (`services/api/templates/admin_home.html`).

### 2.1 How a verdict reaches an open task page

| Option | The learner gets | The learner loses |
|---|---|---|
| A. The server-sent stream that runs today (`services/api/src/verdict_routes.cpp:434`) | the verdict arrives without a reload; the page stays where it is; no request while nothing changes | one open connection per tab, capped at two per session and closed after 20 s; a proxy that buffers or strips event streams breaks it |
| B. A request-driven refresh — htmx partial or a small fetch fired by the submit or by a button | the same rendered fragment, over the page's existing HTML mechanism; no long-lived connection | the change is shown late or costs a poll; a poll costs one database read per screen per interval and multiplies with open screens |
| C. A manual reload | nothing new to learn or to break; one request | the learner has to know to reload; a judging delay looks like a missing verdict |

### 2.2 How a task is presented

| Option | The learner gets | The learner loses |
|---|---|---|
| A. One page per task plus the filtering list, as today (`services/api/src/page_routes.cpp:319,441`) | a stable URL per task; the list can filter by stage, band and topic; back/forward work | two screens for one decision; choosing a task is a navigation, then another one to submit |
| B. A list that carries the selected task inline (master–detail) | filter and read in one place; the list keeps its state while the task opens | one long page; the task no longer has its own shareable URL unless a route still serves it; small screens split badly |
| C. The list filters down to one task and becomes the task page | one screen throughout; the filter state is the task | the list is no longer scannable beside a task; a filter typo has no list to fall back to |

### 2.3 How an administrator acts

| Option | The administrator gets | The administrator loses |
|---|---|---|
| A. Per-screen forms with typed ids, as today (`services/api/templates/admin_home.html`) | every action is a form with a token; one place to see all capabilities; no row markup to maintain | the operator must copy a UUID from the roster and paste it; two fields (`learner_id`, `admin_id`) invite the wrong one |
| B. Per-row action buttons on the roster | one click on the row; no identifiers typed; the intention is next to the row | every row needs a form and a token; the roster becomes a control surface, not a read-only list; accidental clicks need confirmation |
| C. A batch screen over a selection | one act for a set — approve or revoke several at once | selection state, a bulk endpoint and a way to undo; the audit row per learner stays, but the screen's intent is more complex |

### 2.4 The client dependencies

| Option | What it buys | What it costs |
|---|---|---|
| Keep htmx loaded as today (`design/pages/layout.tsx:50`) | one request per page for a capability already vendored | nothing uses it today; a reader cannot tell whether partial refresh is intended |
| Remove it | one fewer script and one fewer dependency on every page | a request-driven refresh in §2.1 B must be built another way |
| Adopt it for the panels | partial refresh without a new stream file | two interaction mechanisms beside the two streams (`web/public/verdict.js`, `web/public/generation.js`), and a third page-specific script when the next panel arrives |

No option above is proposed; §6 asks the owner to choose.

## 3. Styling: what the tree fixes, and what is genuinely open

### 3.1 Already fixed — not open for a choice

- **One palette.** `web/tokens.css` declares every colour, type and spacing token (`web/tokens.css:33-61`),
  and `web/app.css` imports Tailwind and maps the DaisyUI theme onto those tokens
  (`web/app.css:1-40`). The stylesheet the pages load is generated from it by
  `bun run build:css` (`package.json:60`) into `web/public/app.css`. The repository's invariant says
  a second palette file is the duplicated-design-system defect (`AGENTS.md:219`), so a page cannot
  bring its own colours.
- **The Thai typography rules.** The token layer carries them because they are where this direction
  breaks on Thai text (`web/tokens.css:5-14`): hierarchy never uses uppercase (Thai has no case),
  body line-height is 1.7 and compact 1.5 — never below 1.45 — so stacked vowels and tone marks are
  not clipped, and `font-synthesis: none` stops the browser slanting glyphs the family lacks.
  `:lang(th)` owns its line-height (`web/tokens.css:93`) and the same four rules are stated in the
  repository (`AGENTS.md:220-222`). The one face is Arundina Sans Mono, deliberately not subset by
  `unicode-range`, because a subset would hand Latin to the system mono and break Thai/Latin column
  alignment (`web/tokens.css:5-31`).
- **No inline script or style.** The edge sends `Content-Security-Policy` with `script-src 'self';
  style-src 'self'` (`deploy/Caddyfile:58`), the deployment gate refuses a report-only or missing
  policy and requires the report route (`tools/check-deploy.sh:386-397`), and the report endpoint is
  `/csp-report` (`services/api/src/main.cpp:89`). Every page script is an external file under `web/public/`
  (`design/pages/layout.tsx:50`, `services/api/templates/task.html`, `services/api/templates/admin_generate.html`).
- **One shell for all pages.** `design/pages/layout.tsx` owns the document head, the stylesheet link,
  the site name, the navigation, the level meter and the language switch; every one of the thirteen
  templates is a `Layout` body. `design/render.tsx` is the registry, and `tools/port-templates.ts`
  generates the templates from the design sources — a page is never hand-edited
  (the templates are generated from the design package).
- **A reduced-motion floor.** `web/tokens.css:97-99` turns transitions and animation off under
  `prefers-reduced-motion`, so motion is never required to understand a state.

### 3.2 Genuinely open — with the cost of each

| Question | Option and what it costs | The other option and what it costs |
|---|---|---|
| Page composition beyond one centred column | keep the single column (`max-w-5xl`, `design/pages/layout.tsx`) — wide screens stay airy, dense screens scroll | add a sidebar or a split pane — a new shared shell and a design review of all thirteen pages |
| Responsive behaviour | keep the utility classes only (the templates carry Tailwind spacing and width classes, e.g. `services/api/templates/tasks.html`) — small screens are unproven rather than designed | add page-specific breakpoints — a pass over every template and a real-device check for each page |
| A component set | build widgets from the existing tokens — each widget is reviewed once and cannot drift from the palette | adopt a UI kit — a mapping pass over the theme and the risk `AGENTS.md:219` names (a second palette file) |
| A second typeface | keep the one mono face (`web/tokens.css:14-31`) — emphasis stays weight or accent | add a display or body face — the Thai/Latin alignment the direction exists to guarantee has to be re-measured |
| Motion | keep the reduced-motion floor and no transitions — nothing is conveyed by movement | add state transitions — a reduced-motion branch per component, or the floor is silently broken |
| Copy strategy | page copy stays bilingual at render time through `label()` (`services/api/include/cms/api/web.hpp`), while a public setting is one string (`docs/settings.md`, the retention notice row) — one value cannot say two languages | make the setting per-locale — a catalogue and schema change for every such key; or move copy into a content file — a second copy path beside the templates |
| Empty and error states | keep the canned template strings (for example `services/api/templates/progress.html` shows a no-activity line) — a page never renders invented material | add per-page empty and error designs — model keys, copy and a state diagram per page |
| Density | keep the 4 px scale `--s-1` … `--s-6` (`web/tokens.css:57-63`) — one rhythm everywhere | add a compact or comfortable mode — a second scale beside the first, and a page-level switch |

## 4. Per-role obligations, page by page, and the gaps

The table states what each of the three roles needs to accomplish on each page, whether the page
gives it today, and the file that decides it. "Not the page's job" marks a role the page carries no
obligation for.

| Page | Learner | Administrator | Operator |
|---|---|---|---|
| Home | where am I and what next — the stage, its done/total and the next task, plus the level meter (`services/api/src/page_routes.cpp:247-291`, `design/pages/home.tsx`) — met | preview the curriculum a learner sees — the same public page serves it; the panel has no preview or impersonation link (see G5) | confirm the site serves a curriculum — met by the public page |
| All tasks | filter by stage, band and topic, then choose a task (`services/api/src/page_routes.cpp:441-540`) — met | find a draft or hidden task to edit — met only when holding `content:read` (`services/api/src/page_routes.cpp:465-480`); the rows carry no draft/hidden marker (`services/api/templates/tasks.html`, `services/api/src/web.cpp:297`) — a reader cannot tell which rows are visible because of the capability | not the page's job |
| Task | read the statement, see the limits and one sample, submit and watch the verdict (`services/api/src/page_routes.cpp:319-380`) — met, except the submit form carries no token (G1) | read a hidden or draft task and know why it is hidden — met (`content:read`, same route; the remark in the page model says when a hidden task is shown) | not the page's job |
| Progress | own attempts and solves per topic, with last dates (`services/api/src/progress_routes.cpp:26-60`) — met | a class's or a school's progress — the route refuses every non-learner (`services/api/src/progress_routes.cpp:40-45`), and no admin route reads progress (G3) | not the page's job |
| Settings | not the page's job — a learner session is refused | change a value when holding `settings:write` (`services/api/src/page_routes.cpp:385-420`; `services/api/src/main.cpp:161-205`) — met | see and change the site's runtime settings; a secret is set but never read back (`services/api/src/main.cpp:180-190`, `bun run check:settings`) — met |
| Sign in | sign in (`services/api/src/auth_routes.cpp:145,157`) — met | sign in on the panel listener — the same route is registered globally, and the panel gate is the listener plus a capability (`services/api/src/admin_routes.cpp:107,151`) — met | sign in — met |
| Sign up | register, choosing a school or none (`services/api/src/auth_routes.cpp:198,213`; the dropdown's options come from `services/api/src/auth_routes.cpp:75`) — met | not the page's job | not the page's job |
| Policy | not the page's job (guardian reads it) | not the page's job | not the page's job |
| Administrator panel | not the page's job | the roster and five actions — met, except closing an account has no form (G2); the roster is not scoped by school (G7) | refused without `user:read` (`services/api/src/admin_routes.cpp:169`); no read-only console (G5) |
| Authoring form | not the page's job | author a draft (`services/api/src/admin_routes.cpp:797,820`) — met | cannot open the form without `content:write` (`services/api/src/admin_routes.cpp:204`) — folded into G5 |
| Generation | not the page's job | create a job and watch its steps (`services/api/src/admin_routes.cpp:822,828`) — met | not the page's job |
| Model registry | not the page's job | add, enable or default a model; the sealed key never shows (`services/api/src/admin_routes.cpp:834,840,501`) — met | read the page when holding `settings:read` (`services/api/src/admin_routes.cpp:644`); only `settings:write` changes it — separation by write capability, enough for inspection |
| Schools | not the page's job | add a school and read the list (`services/api/src/admin_routes.cpp:846,852`) — met | refused without `user:write` (`services/api/src/admin_routes.cpp:718`; G4) |

### How two-role pages separate the roles today

- **Learner pages and the panel are separate surfaces.** The learner pages sit on the public
  listener; every panel route first refuses a request that did not arrive on the panel listener
  (`services/api/src/admin_routes.cpp:107,151`), then checks its own capability (the lines cited per page).
  The session cookie is shared, so one sign-in serves both.
- **A task page serves a learner and an administrator by capability.** `content:read` lets an
  administrator see a draft or hidden task on the same page (`services/api/src/page_routes.cpp:319-380`);
  a learner sees only what the audience admits. That is enough for reading, but the list carries no
  marker (G8), so an administrator cannot tell at a glance which rows only they can see.
- **The operator is a capability, not a page.** Only `/settings` answers an operator without an
  administrator capability (`services/api/src/page_routes.cpp:385-420`); `/metrics` and `/healthz` answer
  anyone (`services/api/src/main.cpp:76,100`). Every other panel page needs an administrator capability, so
  an operator who must inspect without changing has no surface (G5).
- **Public pages carry no separation.** Home, sign-in, sign-up and policy have no role gate; the
  policy page is reachable only through the sign-up form (G6).

### The gaps these obligations expose

| # | Gap | Evidence |
|---|---|---|
| G1 | The task submit form carries no form token, while every panel form carries one | `services/api/templates/task.html` (no `csrf_token` field), `services/api/src/main.cpp:129-155` (the route reads the session and the source only); contrast `services/api/templates/admin_home.html` |
| G2 | Closing an account has an action but no screen: an administrator cannot close one from the panel | `services/api/src/admin_routes.cpp:817` registers the POST; `services/api/templates/admin_home.html` lists five actions and none of them is close; the raw request is documented in `docs/infra/single-server.md` |
| G3 | A teacher or administrator cannot see a learner's progress; the page is learner-only | `services/api/src/progress_routes.cpp:40-45` refuses every non-learner; no progress route in `services/api/src/admin_routes.cpp` |
| G4 | The schools page needs `user:write` even to read, so an operator or a read-only administrator cannot see the list | `services/api/src/admin_routes.cpp:718` (GET authorises `user:write`) |
| G5 | An operator has no read-only console: the panel home needs `user:read`, the authoring form `content:write`, the schools page `user:write` | `services/api/src/admin_routes.cpp:169,204,718`; the only operator surface is `services/api/src/page_routes.cpp:385-420` |
| G6 | The retention policy page has no link from the shared shell; a guardian reaches it only through sign-up | `design/pages/layout.tsx:34-80` (nav is `/`, `/tasks`, `/signin`, the level meter and the language switch); `services/api/templates/signup.html` links `/policy` |
| G7 | Schools are recorded but not used to scope or group the roster | `services/api/src/admin_page.cpp:286-315` (learner rows carry id, handle, status and level, no organisation); the schools page exists separately (`services/api/src/admin_routes.cpp:846`) |
| G8 | The task list does not mark draft or hidden rows, so the capability's effect is invisible | `services/api/src/web.cpp:297` (the list model has no visibility field); `services/api/templates/tasks.html` renders title and topics only |

The six numbered gaps the research brief expected are G1 to G6; G7 and G8 are the two further gaps
the per-page obligations exposed while checking the tree.

## 5. What is not built

Each item below was looked for and not found; the search scope is named so a reader can repeat it.
None is described as if it existed.

- **A syllabus-gap view.** `design/pages/` holds the thirteen page sources plus the shell
  (§1); `services/api/templates/` holds thirteen templates; none of `services/api/src/page_routes.cpp`,
  `services/api/src/admin_routes.cpp` or the routes in `services/api/src/main.cpp` registers such a view. Not built.
- **A screen that closes an account.** The action is registered
  (`services/api/src/admin_routes.cpp:817`) and `services/api/templates/admin_home.html` lists five actions, none of
  which is close; the request is documented for the operator in
  `docs/infra/single-server.md`. Not built (G2).
- **A teacher or administrator progress view.** `GET /progress` refuses every non-learner
  (`services/api/src/progress_routes.cpp:40-45`), and no progress route exists in
  `services/api/src/admin_routes.cpp`. Not built (G3).
- **A submission history.** The task page's verdict panel reads the newest verdict for that task
  (`services/api/src/verdict_routes.cpp:403,434`); no route lists a learner's submissions. Not built.
- **A read-only operator console.** Every panel page checks an administrator capability
  (the lines in §4); the only operator surface is `/settings`. Not built (G5).
- **A per-school learner roster.** The panel model's learner rows carry id, handle, status and level,
  not an organisation (`services/api/src/admin_page.cpp:286-315`); schools exist only as a list and a form
  (`services/api/src/admin_routes.cpp:846,852`). Not built (G7).
- **A draft or hidden marker on the task list.** The list model has no visibility field
  (`services/api/src/web.cpp:297`) and `services/api/templates/tasks.html` renders title and topics only. Not built (G8).
- **Dashboards.** `deploy/prometheus/prometheus.yml` scrapes host and service targets, but no Grafana
  dashboard definition ships: the deploy tree has `deploy/prometheus/` and no grafana directory
  under `deploy/`, and `deploy/stack.template.yml` starts Grafana with no provisioned dashboards. An
  operator reads raw metrics at `/metrics`, not a dashboard.
- **A policy link in the shared shell.** `design/pages/layout.tsx:34-80` carries `/`, `/tasks`,
  `/signin` and the language switch; the only link to `/policy` is on the sign-up form
  (`services/api/templates/signup.html`). Not built (G6).

## 6. Decisions that must be taken before any code

Each question lists the options with what the user gains and what the user loses; this document
chooses none of them. The costs are the ones stated in §2 to §5.

### Q1. How should a verdict reach an open task page?

- **A. Keep the server-sent stream** (`services/api/src/verdict_routes.cpp:434`). Gains: the verdict appears
  without a reload, and nothing is requested while the verdict does not change. Costs: one open
  connection per tab, capped at two per session and closed after 20 s, and a proxy that buffers
  event streams breaks it.
- **B. Drive the refresh by a request** — a small fetch fired by the submit, or an htmx partial.
  Gains: the page's existing HTML mechanism, no long-lived connection. Costs: the change appears
  late or a poll reads the database per open screen per interval.
- **C. A manual reload.** Gains: nothing new to run or to break. Costs: the learner has to know to
  reload, and a judging delay looks like a missing verdict.

### Q2. Should a task be one page, or one list with the task inside it?

- **A. One page per task plus the filtering list, as today** (`services/api/src/page_routes.cpp:319,441`).
  Gains: a stable URL per task and a scannable list. Costs: two screens for one decision.
- **B. A list that carries the selected task inline.** Gains: filter and read in one place. Costs: a
  long page, a task without its own URL unless one is kept, and a cramped small screen.
- **C. A list that filters down to the one task.** Gains: one screen throughout. Costs: no scannable
  list beside the task, and a filter typo has no fallback.

### Q3. How should an administrator act on a learner?

- **A. Per-screen forms with typed ids, as today** (`services/api/templates/admin_home.html`). Gains: every
  action is a form with its token and one place lists all capabilities. Costs: the operator copies a
  UUID from the roster, and two id fields invite the wrong one.
- **B. Per-row buttons on the roster.** Gains: one click next to the row, no id typed. Costs: every
  row becomes a form and a token, the roster becomes a control surface, and accidental clicks need
  confirmation.
- **C. A batch screen over a selection.** Gains: one act for a set. Costs: selection state, a bulk
  endpoint, and an undo story the audit trail does not provide.

### Q4. What should the loaded htmx do?

- **Keep it loaded as today** (`design/pages/layout.tsx:50`). Gains: a partial-refresh capability is
  already vendored. Costs: every page pays one request, and nothing uses it, so a reader cannot tell
  whether partial refresh is intended.
- **Remove it.** Gains: one fewer script and one fewer dependency on every page. Costs: a
  request-driven refresh in Q1 B must be built another way.
- **Adopt it for the panels.** Gains: partial refresh without a new stream file. Costs: a second
  interaction mechanism beside the two streams, and a third page script at the next panel.

### Q5. What should the task submit form do about a form token?

- **Add a token to the form and check it** like every panel form (`services/api/templates/task.html`,
  `services/api/templates/admin_home.html`). Gains: the submit stops being the one write without a token.
  Costs: the page's model and the route both gain a field (`services/api/src/main.cpp:129-155`), and a
  learner who left the page open past the session expiry gets a refusal that needs an explanation.
- **Rely on the session cookie's `SameSite=Lax` and the CSP's `form-action 'self'`**
  (`deploy/Caddyfile:58`). Gains: no new field. Costs: a cross-site form post is blocked by the
  attribute, but a same-site script defect or a token-less replay inside the site is not.

### Q6. Where should closing an account live?

- **A form on the administrator panel**, beside the five actions (`services/api/templates/admin_home.html`).
  Gains: the action becomes visible where the roster is. Costs: one more destructive control on a
  screen that lists minors, and a confirmation step.
- **A `cmsctl` command** (the socket surface already carries the action,
  `services/api/src/admin_routes.cpp:817`). Gains: no screen and no accidental click. Costs: the operator
  needs the socket tool, and the panel no longer shows the capability it grants.
- **Keep the raw request** documented in `docs/infra/single-server.md`. Gains: nothing changes.
  Costs: a reader cannot close an account from the product, only by hand.

### Q7. How should a teacher or administrator see progress?

- **Extend `/progress` with a role branch** (`services/api/src/progress_routes.cpp:40-45`). Gains: one
  progress view and one query. Costs: the page now answers two audiences and needs a class selector,
  which the model does not have.
- **A separate page under the panel**, for example `/admin/progress`. Gains: the learner page stays
  one learner's. Costs: a new route, template and model beside the existing one.
- **Defer it.** Gains: nothing to build now. Costs: G3 stays a gap, and a teacher keeps no overview.

### Q8. How should an operator inspect without changing?

- **Grant operators the existing read capabilities.** Gains: no new page. Costs: an operator then
  holds `user:read` or `user:write` and can act, which defeats the separation the capabilities keep.
- **A read-only console with its own capability.** Gains: inspection without an action. Costs: a new
  capability, a schema row for it, a page per surface, and a grant decision for each operator.
- **Leave it settings-only.** Gains: nothing to build. Costs: G5 stays a gap.

### Q9. How should schools appear in the roster?

- **Show the school and filter by it on `/admin`.** Gains: the recorded school becomes useful. Costs:
  the panel model gains a field and the roster query a join (`services/api/src/admin_page.cpp:286-315`).
- **A per-school roster page.** Gains: a school's own administrator sees only their school. Costs:
  a route, a page and a grant decision per school.
- **Leave schools as reference data.** Gains: nothing to build. Costs: G7 and the school column
  stay a gap.

### Q10. Where should the retention policy be linked?

- **The shell footer**, beside the notice. Gains: every page can reach it. Costs: a footer link on
  the public pages and one shared-shell edit (`design/pages/layout.tsx`).
- **The shell navigation.** Gains: the link is as visible as the task list. Costs: the nav grows a
  fourth item, and a public policy sits among learner actions.
- **Sign-up only, as today.** Gains: nothing changes. Costs: G6 stays a gap, and a guardian finds
  the policy only at the moment of registration.

Nothing in this document is decided. Q1 to Q10 are for the owner; each answer becomes the
specification for the code that follows it.
