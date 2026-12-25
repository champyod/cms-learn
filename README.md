# cms-learn

A competitive-programming learning platform: one shared task bank, two student-chosen paths
(**USACO ladder** and **IOI path**), and its own sandboxed judge. It runs beside the contest stack
(`cms-docker`) and never reads or writes contest data.

**Audience:** 30–60 students at launch, desktop and mobile, Thai and English.

## Start here

| You want | Read |
|---|---|
| What is being built, in what order, with what proof | [`docs/plan.md`](docs/plan.md) |
| What was decided and what it costs | [`docs/decisions/`](docs/decisions/) |
| Packages, images and tools, with versions and licences | [`docs/dependencies.md`](docs/dependencies.md) |
| The database and the invariants it enforces | [`docs/schema.md`](docs/schema.md) |
| The domain model | [`docs/content-model.md`](docs/content-model.md) |
| Server sizing, exposure and the operator checklist | [`docs/infra/single-server.md`](docs/infra/single-server.md) |
| Feature-by-feature state | [`FEATURES.md`](FEATURES.md) |
| Rules a contributor or agent must follow | [`AGENTS.md`](AGENTS.md) |

## What exists today

| Area | State | Where |
|---|---|---|
| Content model | **shipped** — 33 tags, 2 routes, 8 stages of tags with difficulty bands, TH+EN labels | `content/` |
| Content gate | **shipped** — schema and reference integrity, 15/15 falsification cases | `tools/validate-content.ts` |
| Seed tasks | **2 drafts**, bilingual, references reproduce their own examples | `content/tasks/` |
| Design tokens | **shipped** — `judge mono`, contrast measured, Thai rules in the token layer | `web/tokens.css` |
| Identity | **shipped** — the mark, its favicon, mono and tile builds | `design/logo.svg` |
| Backend services | **partly built** — C++26 libraries and tests for all eight services, gateway routes, judge worker, generator daemon; auth/control/bank/classroom/submission have no executable target yet | `services/`, `core/`, `db/`, `generator/` |
| `cmsctl` | **C++26** — CMake target; the Rust `Cargo.toml` tooling is retired (ADR 0075) | `cmsctl/` |
| Deployment contract | **gated** — single-server compose, digest pins, per-service step-ca 24h mTLS, Caddy bouncer + separate AppSec, Garage v2, Valkey, NATS JetStream, PostgreSQL 18, per-profile OTel routing, WAL-G time-based PITR + restic data/meta backups + real PITR drill | `deploy/`, `tools/check-deploy.sh` |
| Schema *tooling* | **legacy** — `deploy/schema/` and `deploy/plan/` serve the retired monolith tools; per-service `dbmate` migrations live under `services/*/migrations/` | `services/*/migrations/` |

The data layer, the design foundation, the backend service libraries, and the deployment contract
are real and gated. Service image buildability is tracked in `deploy/services/targets.json`: only
gateway, judge, and generator have executable targets today. A document claiming more is wrong.

## Architecture

```
  student · teacher (TH/EN)
        │  HTTPS (TLS 1.3)
  ┌─────▼──────────────┐  proxy    Caddy 2.11.7 + CrowdSec bouncer, rate limits, scoped WAF exemptions
  └─────┬──────────────┘  crowdsec CrowdSec LAPI + appsec-virtual-patching (inline 7422)
        │  edge network
  ┌─────▼──────────────┐  gateway  C++26 Drogon BFF, typed HTML + /api/v1, zero DB credentials
  └──┬──────────────┬──┘
     │  step-ca 24h mTLS + PASETO assertions (gRPC)
     │  ┌───────────▼──────────┐  auth · control · bank · classroom · submission · generator
     │  │  one PostgreSQL 18 DB each, via NATS JetStream outbox and Valkey cache
     │  └───────────┬──────────┘
     │  ┌───────────▼──────────┐  judge    nsjail + Kafel + cgroups v2, zero DB credentials, no egress
     │  │  internal network    │           consumes CMS_JUDGE_JOBS, reads Garage S3
     │  └──────────────────────┘
  ┌──▼──────────────────────┐  PostgreSQL 18.6 · Garage S3 (3900) · Valkey · NATS JetStream
  └─────────────────────────┘
        │  /run/cmslearn/admin.sock  (SO_PEERCRED, never public)
  cmsctl — C++26, no DATABASE_URL
```

Two languages, each for a reason it earns: **C++** for the eight services, the shared domain core,
the judge supervisor, and `cmsctl`; **TypeScript** for the content gate and the CodeMirror island.
The browser is HTML and CSS, because that is what browsers execute. The Rust `Cargo.toml` tooling is
retired (ADR 0075); the full language comparison is in `docs/decisions/0004`.

## Repository layout

```
core/       the shared C++ library: capabilities, settings, schema access, errors
db/         sqlpp23/libpq access and migrations helpers
services/   the eight C++26 services: gateway, auth, control, bank, classroom, submission, judge, generator
generator/  the preserved 7-step task generation pipeline
references/ testlib checkers and reference solutions, built and run by check:cpp
cmake/      compiler options and sanitizer configuration, declared once
cmsctl/     C++26 administrative client over the admin UDS
web/        tokens.css, fonts, static assets and islands
content/    the bank: tags, routes, stages, tasks — data, not code
deploy/     compose, Caddyfile, CrowdSec, step-ca, Garage, Valkey, NATS, otel, obs profiles, backup
tools/      the gates and their falsification harnesses
design/     the mark, its usage variants, and the brief behind them
docs/       plan, decisions, dependencies, schema, content model, architecture, infra
```

`content/` is the single source of truth. No tag label, stage order or time limit is
hardcoded in a service.

## Getting started

Requirements: **Bun 1.3.14** (the gates and their falsification harnesses are TypeScript), `python3`
for the shell gates that read JSON — `check-deploy.sh` and the legacy shell gates — `docker` with
Compose v2 for `check:deploy`, `g++` to build seed references, plus `cmake`, `ninja` and `vcpkg`
for the C++ workspace.

```bash
git clone https://github.com/champyod/cms-learn.git
cd cms-learn
bun install
bun run gate:all        # the local full proof; CI's full lane runs gate:fast and the deployment and security jobs run the rest
```

What runs today:

```bash
bun run validate            # content integrity, with the counts it scanned
bun run check:references    # every reference builds under -Werror and reproduces its examples
bun run check:deploy        # compose topology, digest pins, profiles guard, WAF exemptions, PITR/backup contract
bun run check:security      # secrets, fixable CVEs, deployment hardening
bun run check:cpp           # every C++ unit in the preset under ASan + UBSan, warnings fatal, runnable ones executed
bun run check:live          # the [live] Catch2 cases and the 12 Wave 7 service suites run against a scratch PostgreSQL cluster
bun run check:judge         # a claimed submission becomes one verdict: compile, run, checker, row
bun run check:visibility    # the serving query hides a task visible to nobody and serves a granted one
bun run check:scaffold      # the C++ workspace and the pinned dependency set
```

`check:cpp` has two lanes, chosen by `CMS_CPP_PRESET`: `safety-core` skips the api build and is the one
CI runs on every pull request, while `safety` compiles the api too and is the one a push, the nightly
schedule and a manual run take, followed there by `check:cpp:falsify`.

The identity is `design/logo.svg` — a frame with one edge interrupted, and a unit already past it —
with `logo-16`, `logo-mono` and `logo-tile` beside it for the favicon, single-colour and app-tile uses.
`design/logo-brief.md` states what the mark carries and why each element is where it is.

## Gates

| Gate | Proves |
|---|---|
| `bun run validate` | every reference resolves; no tag twice in a stage; every tag placed by a stage; no published task without machine evidence; every task reachable by a stage |
| `bun run validate:falsify` | the gate exits non-zero on 14 real defects, including an empty bank |
| `bun run check:references` | every reference compiles under `-Werror` and reproduces its own examples |
| `bun run check:deploy` | single-server topology: digest pins, only proxy public, judge internal-only, zero docker.sock, per-service step-ca 24h mTLS + issuance/renewal, Caddy bouncer + separate AppSec on non-exempt routes, scoped exemptions with compensating controls, Garage/Valkey/NATS/PostgreSQL 18/OTLP 4317, obs-guard startup wiring + budgets + per-signal routing + retention, WAL-G time-based PITR + restic data/meta backups + isolated real-PITR drill, bootstrap roles/migrations |
| `bun run check:security` | no secret in the tree, no dependency with a fixed CVE, no deployment misconfiguration at MEDIUM+ |
| `bun run check:cpp` | every unit in the chosen preset compiles under ASan + UBSan with `-Werror` and `_GLIBCXX_ASSERTIONS`, and every runnable one is executed — the `safety-core` lane, no api build, on a pull request; the `safety` lane, api built, on a push, the nightly run and a manual run |
| `bun run check:cpp:falsify` | a use-after-free, a signed overflow, an out-of-bounds read and a warning each fail with the right reason; a clean file stays green |
| `bun run check:live` | the `[live]` Catch2 cases (generator suites on `cms_generator`'s migrated schema) and the 12 Wave 7 service suites (auth, control, bank, classroom, submission, gRPC transport) run against a scratch cluster with the roles template applied; a skipped or empty selection fails |
| `bun run check:judge` | a claimed submission is compiled, run through the sandbox, checked and written back as one verdict |
| `bun run check:visibility` | the real serving query hides a task with no visibility row and serves a task granted to the viewer; a session uuid binds to its serial id |
| `bun run check:scaffold` | the C++ workspace configures, the overlay ports are present, the dependency manifest resolves, and the CLI crate is well formed |

A green run prints what it scanned, so an empty bank cannot pass as coverage. Every falsification
harness works on a throwaway copy and never mutates the working tree.

## Authoring content

**Add a tag** — append it to `content/topics.json`, then name it in a stage of a route. A tag no stage
names fails the gate, and so does the same tag twice inside one stage.

**Add a task** — create `content/tasks/<slug>/` with `task.json`, one statement per locale,
`solutions/main.cpp` and `examples/N.in`/`N.out`. A task stays `draft` until verification records all
three methods (`reference-pass`, `bruteforce-differential`, `limits-measured`) and test data exists.

Model, cache key and serving policy: [`docs/content-model.md`](docs/content-model.md).

## Design constraints that are not negotiable

1. **Thai has no uppercase.** `text-transform: uppercase` is a no-op on Thai; hierarchy comes from
   size, weight and spacing, and only Latin labels get `--tracking-label`.
2. **Thai marks stack.** Body line-height 1.7, never below 1.45, or vowels and tone marks clip.
3. **Monospace Thai is rare.** Five open families exist. This build ships Arundina Sans Mono (GPL-2+)
   and deliberately does not subset it.
4. **One token source.** `web/tokens.css`; Tailwind maps to those variables instead of redefining
   them.

## Status

The backend architecture is frozen in `docs/architecture/backend-spec.md` and ADRs 0075–0085.
Open decisions: the judge host provider, whether teacher approval is on for the pilot cohort, and the
project licence.

## Licence

Not yet chosen — the operator decides, and nothing is relicensed implicitly. The vendored font
`web/public/fonts/ArundinaSansMono.ttf` is **GPL-2+**, with its licence text beside it.
