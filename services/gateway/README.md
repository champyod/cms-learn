# Gateway

The Wave 5 Web/BFF gateway. It serves server-rendered HTML, HTMX partials, SSE streams, and the
`/api/v1` JSON/SSE API from typed C++26 components. It has no database client and links no libpq.

The live backend (`cms_gateway_live`) calls Auth, Bank, Classroom, Submission, and Control over
mTLS gRPC with short-lived PASETO v4.public assertions minted through
`AuthService.MintServiceAssertion`. Unary calls use async gRPC completion-queue callbacks that
resume the Drogon coroutine without pinning a worker thread. Judge progress for SSE streams is read
from one multiplexed, read-only `core::NatsJetStreamClient` pull consumer on
`cms.judge.events.submission.>` (durable `judge-events-gateway-<instance>`,
`deliver_policy=new`); each SSE open performs a short unary `GetSubmission` snapshot bootstrap
(authz, persisted tests, stream topic, `last_seq`), pushes the snapshot frame, then fans out from
`JudgeEventBridge` into `JudgeStreamHub` with independent per-viewer cursors and a bounded recent
event replay buffer. The blocking thread-per-stream `StreamJudgeEvents` proxy is retired.

## Build modes

- **Components-only** (standalone Wave 1 image): `cms_gateway_components` and
  `cms_gateway_components_tests` always build without Drogon.
- **Live transport**: `cms_gateway_live` builds when `cms::proto` and `cms::rpc` are present, and
  `cms_gateway_live_tests` exercises every client plus the SSE bridge against in-process mTLS stub
  services with runtime OpenSSL certificates.
- **HTTP server**: `cms_gateway_server` and `cms_gateway_drogon_tests` build when Drogon and its
  companion static libraries are found in the configured prefix. The server links the Drogon archive
  directly without PostgreSQL: `src/drogon_no_orm.cpp` replaces the ORM manager referenced by
  Drogon's HTTP core so no libpq member is pulled.
- **Solver HTML helper**: `cms_gateway_solver_html` renders the deterministic `FakeBackend` two-sum
  solver page and writes it to stdout; `check:island` uses it as the rendered-page fixture instead
  of the retired Inja template. Run `build/safety/services/gateway/cms_gateway_solver_html`.

Build and test commands (run on the build host):

```sh
cmake --preset wave1-safety && cmake --build --preset wave1-safety -j4 && ctest --preset wave1-safety --output-on-failure
cmake -S . -B build/w5-release -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++ \
  -DCMAKE_PREFIX_PATH=/opt/vcpkg/x64-linux -DVCPKG_TARGET_TRIPLET=x64-linux \
  -DCMS_WITH_API=OFF -DCMS_WITH_JUDGE=OFF -DCMS_BUILD_TESTS=ON -DCMS_LEARN_SANITIZE=OFF
cmake --build build/w5-release --target cms_gateway_server cms_gateway_drogon_tests -j4
ctest --test-dir build/w5-release -R gateway --output-on-failure
bun run services/gateway/tests/js_behavior.test.ts
bun install --frozen-lockfile && bun run build:css
bun run tools/build-island.ts --check
```

## Runtime configuration

Required keys:

- `CMS_GATEWAY_LISTEN_ADDRESS`
- `CMS_GATEWAY_LISTEN_PORT`
- `CMS_GATEWAY_STATIC_ROOT`
- `CMS_GATEWAY_PUBLIC_ORIGIN` (must be `https://host[:port]` with no path, query or
  whitespace; `http://` is accepted only in explicit development mode)

Startup is fail-closed. Missing and invalid keys are collected together into one message and the
process exits non-zero. When `OTEL_EXPORTER_OTLP_ENDPOINT` is set, the gateway starts the thin
OTLP/HTTP exporter on startup, records one span and one RED metric per request
(`http.<METHOD>.<STATUS>` with duration and status-derived error flag), and flushes on graceful
shutdown before the process exits. Live mode also requires the East-West transport keys
`CMS_GATEWAY_AUTH_ENDPOINT`, `CMS_GATEWAY_BANK_ENDPOINT`, `CMS_GATEWAY_CLASSROOM_ENDPOINT`,
`CMS_GATEWAY_SUBMISSION_ENDPOINT`, and `CMS_GATEWAY_ADMIN_ENDPOINT` (the control service); the shared
names `CMS_AUTH_ENDPOINT`, `CMS_BANK_ENDPOINT`, `CMS_CLASSROOM_ENDPOINT`,
`CMS_SUBMISSION_ENDPOINT`, and `CMS_CONTROL_ENDPOINT` are accepted as fallbacks. Endpoint URLs must
be `https://host[:port]` with no path (a bare `/` is accepted), query, fragment, whitespace or
control characters. `CMS_GATEWAY_NATS_URL` (or `CMS_NATS_URL`) must be `nats://host[:port]` or
`tls://host[:port]` in live mode; NATS TLS reads `CMS_NATS_CA_FILE`/`CMS_NATS_CERT_FILE`/
`CMS_NATS_KEY_FILE`/`CMS_NATS_SERVER_NAME` with `CMS_MTLS_*` fallbacks. The task metadata cache
uses `CMS_VALKEY_URL` plus `CMS_VALKEY_PASSWORD_FILE`, `CMS_VALKEY_CA_FILE`, `CMS_VALKEY_CERT_FILE`,
`CMS_VALKEY_KEY_FILE`, and `CMS_VALKEY_SERVER_NAME`; `CMS_GATEWAY_INSTANCE` overrides the hostname
used in durable consumer names. Cache invalidation listens to `cms.control.cache.invalidate` on
`CMS_CONTROL_EVENTS` (namespace `bank.task`).

Live mode reads the step-ca mTLS material from `CMS_MTLS_CERT_FILE`, `CMS_MTLS_KEY_FILE`, and
`CMS_MTLS_CA_FILE` (defaults `/var/lib/cms-learn/tls/tls.crt`, `tls.key`, `ca.crt`), presents the
`cms-gateway` identity, and expects peer SANs `cms-auth`, `cms-bank`, `cms-classroom`,
`cms-submission`, and `cms-control`. Missing certificate files fail startup loudly. Incoming
requests are verified through `VerifyBrowserSession`; the stable session id keys SSE ownership,
and the CSRF token issued at sign-in is kept in the `__Host-cms_csrf` host cookie for the page and
API forms while the auth service validates it against the stored hash.

Mode guard: `CMS_GATEWAY_MODE` defaults to `production`. The fake backend is enabled only with
`CMS_GATEWAY_MODE=development` and `CMS_GATEWAY_DEV_FAKE=1`; that combination is refused in
production mode. Production, or development with `CMS_GATEWAY_DEV_FAKE` unset/`0`, always selects
the live gRPC backend.

`GET /healthz` answers `200 ok` without authentication for liveness probes.

## Concurrency, proxy and stream cursors

- `CMS_GATEWAY_IO_THREADS` sets the Drogon event-loop thread count (default 4, range 1..64).
- `CMS_GATEWAY_WORKERS` sets the total blocking worker size (default 8, range 1..64), split into a
  read pool (`GET`/`HEAD`/`OPTIONS`) and a write pool with bounded queues (default depth 64 each).
  A full queue returns `503` with `Retry-After: 1` instead of growing an unbounded backlog. Router
  handling starts on a pool thread, suspends on async gRPC completions, and resumes on the event
  loop. For the 1.0 CPU / 512 MB deploy profile set `CMS_GATEWAY_IO_THREADS=2` and
  `CMS_GATEWAY_WORKERS=8`.
- The SSE heartbeat, TTL and bridge maintenance tick runs on a dedicated timer thread, separate
  from the request workers. Each tick is skipped if the previous one is still running.
- Shutdown (SIGTERM/SIGINT) stops accepting work, cancels in-flight worker calls through
  `CancelToken` hooks, drops queued tasks without running them, resumes every suspended request
  coroutine with a 503 on the event loop so Drogon can release its request, response and
  connection objects, stops judge event subscriptions, closes SSE streams, and bounds the worker
  join (detach after the grace window). Worker completion never queues coroutine resumption on a
  stopped event loop.
- Events published for a reserved SSE stream are buffered until the sink attaches, then flushed
  in order before live delivery, so a frame produced while the stream is being set up is not lost.
- The HTTP body limit is raised to cover the 2 MiB reverse-proxy cap with headroom.
- The live judge stream pushes a `snapshot` frame from the persisted `GetSubmission` result before
  buffered JetStream events; each SSE viewer keeps its own sequence cursor so students, teachers and
  multiple tabs can watch one submission, and reconnecting viewers replay cached recent frames.
- `POST /api/v1/tasks/{id}/statement/preview` proxies `BankService.PreviewStatement` (Markdown and
  LaTeX to sanitized Native MathML) as an HTMX fragment validated by `TrustedHtml` and served under
  strict CSP with `locale_tag` resolution (`lang`/`locale_tag`/`Accept-Language`/actor/default).
  The compiled EN/TH chrome catalog lives in `messages.hpp` and `web/public/verdict.js`; only the
  verified EN and TH interface dictionaries are shipped.
- `CMS_GATEWAY_TRUSTED_PROXIES` lists comma-separated IPs/CIDRs whose `X-Forwarded-For` header is
  trusted (default loopback only; `none` trusts no proxy). The resolved client address is
  forwarded to auth for rate limiting; untrusted peers always keep the TCP peer address.
- Live judge events start from the request cursor: `Last-Event-ID` (`<run_id>:<seq>`) or the
  `after_event_seq`/`cursor` query parameter, passed through to `StreamJudgeEvents` so reconnects
  replay missed events without duplicates.
- Human teacher sessions arrive as `ACTOR_KIND_TEACHER` and assertions carry actor kind `teacher`;
  machine principals keep actor kind `service`.

## Static assets

`web/public/app.css` is generated by `bun run build:css` from `web/app.css` and `web/tokens.css` and
is gitignored. `web/public/island.js` and its licence are generated by
`bun run tools/build-island.ts` with `--check` validation. `web/public/gateway.css` is the
hand-authored token-only stylesheet for Thai typography, statement layout, focus states, contrast
and touch target rules.

`web/public/htmx.min.js` is vendored unmodified htmx 2.0.4 (upstream htmx.org@2.0.4, 0BSD licence in
`web/public/htmx.LICENSE.txt`, source URL and sha256 checksums in `web/public/htmx.PROVENANCE.txt`).
The gateway JS listens to the classic 2.x event names (`htmx:beforeRequest`, `htmx:afterRequest`,
`htmx:beforeSwap`, `htmx:afterSwap`, `htmx:afterSettle`), and the test suite fails if any listened
event name is absent from the vendored bundle.

Regenerate assets with `bun run tools/build-island.ts` (validate with `--check`) and
`bun run build:css`.

## Routes

Pages: `/auth/sign-in`, `/auth/passkey`, `/auth/totp`, `/auth/oidc`, `/auth/step-up`,
`/tasks`, `/tasks/{slug}`, `/submissions/{id}`, `/submissions/{id}/stream`,
`/classrooms`, `/classrooms/{id}/stream|assignments|people|grades|similarity`,
`/admin`, `/admin/accounts`, `/admin/settings`, `/admin/audit`.

Actions: `/auth/password`, `/auth/totp`, `/auth/passkey`, `/auth/passkey/options`,
`/auth/oidc/start`, `/auth/oidc/callback`, `/auth/step-up`, `/auth/sign-out`,
`POST /submissions`, `POST /classrooms/{id}/announcements`.

API: `/api/v1/tasks`, `/api/v1/tasks/{slug}`, `/api/v1/submissions`,
`/api/v1/submissions/{id}`, `/api/v1/submissions/{id}/stream`,
`POST /api/v1/tasks/{id}/statement/preview`,
`/api/v1/classrooms/{id}/assignments|people|grades|similarity`, `/api/v1/admin/overview`.

## SSE policy

Per-session streams are capped at 4 and the process total at 256; several sessions may watch the
same topic with independent cursors. Streams close after 4096 events, after 1 MiB of frames, on a
failed write, or at the 300 s lifetime; `JudgeStreamHub::tick` sends a 20 s keep-alive comment and drops
streams whose write fails. Capacity is checked before streaming headers are sent, so a refused
stream returns 429 or 503 instead of a 200 stream. The slot is reserved atomically before headers
are sent and consumed when the stream attaches. A client that disconnects is cleaned up on the next
failed heartbeat write (bounded by one heartbeat interval, 20 s) or at the latest at the stream TTL
(300 s); a reservation that never attaches is dropped at its TTL. The hub session key is the auth
service's stable session identifier, so a rotated cookie keeps the same stream ownership and cap.
