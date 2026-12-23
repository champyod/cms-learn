# 0072 Adaptive features: the site name is rendered from the setting

Status: accepted 2026-12-18 · decision by the operator

## Context

`docs/adaptive-features.md` reviewed every configuration key for a behaviour that would change when the
operator changes the value. The first candidate, `AF-site.name-1`, points at `site.name`: the catalogue
ships it (text, public, hot, default `CMS Learn`), the settings page writes it through the one settings
service, and `site_name_of` already feeds the shell model of every route — yet the layout emitted the
fixture string `CMS Learn` into `<title>` and the header brand link, so a renamed site still showed the
old name on every page. Three options were put to the operator: bind the already-computed `site_name`
field in the layout, string-replace `CMS Learn` in rendered HTML, or allow raw markup in the value.
The operator accepted **AF-site.name-1** as recommended: enable.

## Decision

The stored site name is rendered through the shell model, autoescaped, with a bounded value:

1. **One field, bound by the layout.** `design/pages/layout.tsx` renders `site_name` through
   `slot(mode, "site_name", site_name)` in `<title>` and in the header brand link, and the generated
   `api/templates/*.html` carry `{{ site_name }}` in both places. `shell_model` already sets the field from
   `site_name_of(*store)` on every route, so the page, the design fixture and the template cannot disagree.
2. **Autoescape is the escaping.** `render_page` and `render_fragment` both set
   `environment.set_html_autoescape(true)`, so the value arrives in the page as text: a site name carrying
   `<script>alert(1)</script>` renders as `&lt;script&gt;alert(1)&lt;/script&gt;` and never as a script
   (OWASP XSS Prevention Cheat Sheet, "Output Encoding", accessed 2026-12-18:
   https://cheatsheetseries.owasp.org/cheatsheets/Cross_Site_Scripting_Prevention_Cheat_Sheet.html).
3. **The write is bounded.** `key_refusal` in `api/include/cms/api/settings_write.hpp` and
   `api/src/settings_write.cpp` refuses, for `site.name` only, a value that is not valid UTF-8, carries a
   control character (C0 U+0000-U+001F, U+007F and C1 U+0080-U+009F), or exceeds 120 Unicode code points
   (`SITE_NAME_MAX_CODE_POINTS`); empty is allowed. `apply_settings`, `plan_setting` and `apply_inside`
   call the same function, so the write, plan and apply paths refuse the same values with the same message,
   naming the key and the reason. Every other key's kind check and message is unchanged.

## Evidence

- **External:** OWASP XSS Prevention Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/Cross_Site_Scripting_Prevention_Cheat_Sheet.html (accessed 2026-12-18): untrusted values are HTML-entity encoded on output, and the application never inserts untrusted data into HTML syntax it does not control.
- **Repo:** `api/src/web.cpp` (`shell_model` sets `site_name`, `render_page` sets `set_html_autoescape(true)`); `api/src/settings_page.cpp` (`site_name_of` reads `site.name`); `design/pages/layout.tsx` (the two slots); `api/templates/*.html` (generated); `api/src/settings_write.cpp`, `api/src/settings_plan.cpp`, `api/src/settings_plan_state.hpp` (the validator and its three call sites).
- **Tests:** `api/tests/auth_pages_test.cpp` asserts the title and header carry the supplied name and that markup is escaped; `api/tests/settings_write_test.cpp` asserts the accepted and refused value shapes; `api/tests/settings_route_test.sh` asserts `/signin?lang=en` carries the written title, that a stored markup name is escaped as text and never raw script, and that a control-character value is refused with HTTP 400 while the row keeps its value.

## Rejected

- **Hardcoded `CMS Learn` in the layout.** The setting is public and writable, and a page that ignores what
  the operator stored contradicts the catalogue's default and the settings page that offers the field.
- **String-replace `CMS Learn` in rendered HTML.** It is fragile, misses every page that never contained
  the literal, and would rewrite content that happened to mention the name.
- **Raw HTML/markup in the value.** A public-tier value inserted as HTML is stored XSS for every visitor and
  there is no sanitizer in the tree (AF-site.name-3, advice OFF).

## Consequences

- Every page — sign in, sign up, policy, tasks, settings, the admin pages and the 404s the shell renders —
  now shows the operator's site name in its title and header; the design fixture still shows `CMS Learn`.
- `site.name` is capped at 120 code points with control characters refused on every write path; a longer or
  control-bearing value is a named `invalid_argument` refusal, not a silent truncation.
- The catalogue table in `docs/settings.md` is unchanged; the Site and identity section states the rendering
  and the cap.
- `FEATURES.md` gains F-043 (web) for the behaviour, with `design/pages/layout.tsx`,
  `api/src/settings_write.cpp`, `api/tests/auth_pages_test.cpp`, `api/tests/settings_route_test.sh` as its
  evidence and `check:cpp` as its gate.

## Amendment, 2026-12-19 — AF-site.name-2: the verification mail carries the site name

The operator accepted **AF-site.name-2** as recommended: enable. The signup verification mail was the
last place the product still wrote the fixture name: `sign_up` built its message with the literal
subject `Your CMS Learn verification code` and the body `Enter this code to verify your address: <token>`,
so a renamed site still mailed the old name. An outbound subject line is a header field, not a page, and
that is a second injection surface for the same stored value.

### Decision

1. **One helper, the one identity.** `verification_mail(settings, email, token)` in
   `api/include/cms/api/accounts.hpp` and `api/src/accounts.cpp` builds the message from the stored
   `site.name`, using the declared default `CMS Learn` when the row is absent. The subject is
   `"Your " + name + " verification code"`; the body stays `"Enter this code to verify your address: " + token`
   byte for byte, so the name is the only new byte in the mail. `sign_up` sends that message through the
   existing `send_mail` when mail is enabled.
2. **The read re-checks the value rule.** A snapshot bypassing the write path — a fixture, a restored row,
   a future writer — can hold a name the write path refuses. `verification_mail` calls
   `key_refusal("site.name", name)` and falls back to the declared default when it is non-empty; an empty
   stored name falls back too, because a subject that reads `Your  verification code` is a blank where the
   identity should be. The write paths still refuse the same values, so this is the second reader of one
   rule, not a second rule.
3. **Every value is a line.** The stored name is checked for the rule's three refusals — valid UTF-8, no C0
   U+0000–U+001F, U+007F or C1 U+0080–U+009F character (CR is U+000D and LF is U+000A, both C0), at most 120
   Unicode code points — and the usable name therefore carries no CR or LF character, which is what keeps it
   one header field. The fallback covers a name the rule rejects; the body's fixed sentence and the hex
   token carry no line break of their own.

### Evidence

- **External:** OWASP Web Security Testing Guide, HTTP Response Splitting —
  https://wstg.owasp.org/latest/11-Injection/19-HTTP_Response_Splitting/ (accessed 2026-12-19): a CRLF
  sequence inside data that reaches a header line ends the field and starts another, so a value that
  reaches a header must not carry one. RFC 9110, HTTP Semantics, §5.5 (Field Values) —
  https://www.rfc-editor.org/rfc/rfc9110.html#section-5.5: a field value is a sequence of field
  characters that never contains carriage return or line feed.
- **Repo:** `api/include/cms/api/accounts.hpp` and `api/src/accounts.cpp` (`verification_mail`, called
  from `sign_up`); `api/include/cms/api/settings_write.hpp` and `api/src/settings_write.cpp`
  (`key_refusal`, the one value rule for the `site.name` key); `api/src/mailer.cpp` (`message_text` places
  the subject on the `Subject:` header line it builds); `core/include/cms/settings_defaults.hpp` (the
  declared default `CMS Learn`).
- **Tests:** `api/tests/accounts_test.cpp` — four non-live `[accounts][unit]` cases: the default snapshot
  gives `Your CMS Learn verification code` and the body with the token; a stored `Example Academy` gives
  `Your Example Academy verification code` and the body with the token; a stored `Evil\r\nBcc:
  victim@example.org` (the exploit path) yields a subject and body carrying neither CR nor LF, and the
  declared default in the subject; an empty stored name falls back to the declared default. The live cases
  in the same file are unchanged.

### Rejected

- **Leave the subject hardcoded.** It keeps a second name in the product: a school renames the site and
  its learners receive mail signed with someone else's name, and the next settings reader has to know
  which surfaces were wired and which were not.
- **Sanitise by stripping line breaks.** Removing CR and LF still mails a crafted name into the subject
  (`EvilBcc: victim@example.org`), and it puts a second value rule in the mail path beside `key_refusal`.
  The declared default is the honest identity when the stored one is not usable.

### Consequences

- A renamed site reaches outbound verification mail as well as every page: the subject carries the stored
  `site.name`, and the body wording is unchanged.
- A stored name that breaks the `site.name` rule, or is empty, never reaches the mail header; the subject
  uses the declared default `CMS Learn`, and `key_refusal` remains the single rule the write paths
  enforce.
- `docs/settings.md` states that `site.name` also appears in the verification mail subject; `FEATURES.md`
  F-043 gains `api/src/accounts.cpp` and `api/tests/accounts_test.cpp` as evidence, and
  `docs/adaptive-features.md` records the decision in its card and ledger.


## Amendment, 2026-12-19 — AF-site.name-3: site.name stays escaped text

Three options were compared for how `site.name` renders: keep escaped text (A), enable sanitized markup
(B), or enable raw HTML (C). Evidence: OWASP XSS Prevention Cheat Sheet (accessed 2026-12-18,
https://cheatsheetseries.owasp.org/cheatsheets/Cross_Site_Scripting_Prevention_Cheat_Sheet.html) —
untrusted values must be output-encoded, and HTML sanitization is a separate, high-risk control the tree
does not have (no sanitizer dependency exists in `docs/dependencies.md` or the API build). The operator
chose **A: keep escaped text**, rejecting B (a sanitizer dependency plus its own XSS corpus and bypass
risk) and C (raw HTML from a public setting is stored XSS on every page). No code changes: the existing
escaping in `api/src/web.cpp` and the profile of `site.name` in ADR 0072 already implement A; a logo
belongs in `brand.logo_light` / `brand.logo_dark`.


## Amendment, 2026-12-19 — AF-site.tagline-1: the site tagline renders under the brand

The operator accepted **AF-site.tagline-1** as recommended: enable. The catalogue ships `site.tagline`
(text, public, hot, default empty) and the settings service already writes it, yet no page read the value:
the layout had no place for a one-line description, and the setting was catalogued and unread.

### Decision

1. **One reader, one shell field.** `site_tagline_of(store)` in `api/include/cms/api/settings_page.hpp`
   and `api/src/settings_page.cpp` reads `site.tagline` the way `site_name_of` reads `site.name` (an empty
   store answers the empty string). `shell_model` in `api/src/web.cpp` takes a trailing
   `site_tagline = {}` and sets `tagline` to the value and `has_tagline` to whether it is non-empty.
   Every model builder that reaches the shell takes the same trailing parameter with the empty default,
   so existing callers and tests keep compiling; every page route — home, policy, task, tasks, progress,
   settings, sign in, sign up, the panel home, task form, generation screen, models and schools — passes
   `site_tagline_of(*store)`.
2. **The layout renders under the brand only when there is a tagline.**
   `design/pages/layout.tsx` wraps the brand link and `<span className="text-xs opacity-70">{{
   site_tagline }}</span>` in a column, the span inside `{% if has_tagline %}` / `{% endif %}`. The
   generated `api/templates/*.html` carry the same block; the design fixture shows the sample text
   `Learn competitive programming`. An empty tagline renders no element at all.
3. **Escaped like every other value.** `render_page` sets `set_html_autoescape(true)`, so a tagline
   carrying markup reaches the page as text: `<script>tag(1)</script>` renders as
   `&lt;script&gt;tag(1)&lt;/script&gt;` and never as a script (OWASP XSS Prevention Cheat Sheet,
   "Output Encoding", accessed 2026-12-18:
   https://cheatsheetseries.owasp.org/cheatsheets/Cross_Site_Scripting_Prevention_Cheat_Sheet.html).
4. **The write is bounded by the same rule.** `key_refusal` in `api/src/settings_write.cpp` now takes a
   cap per key: `site.name` stays 120 code points (`SITE_NAME_MAX_CODE_POINTS`) and `site.tagline` is
   160 (`TAGLINE_MAX_CODE_POINTS`, declared in `api/include/cms/api/settings_write.hpp`); both refuse
   invalid UTF-8 and C0 U+0000-U+001F, U+007F and C1 U+0080-U+009F control characters, naming the key and
   the cap. `apply_settings`, `plan_setting` and `apply_inside` already call it, so the write, plan
   and apply paths refuse the same tagline values with the same message; every existing `site.name`
   message and test is unchanged and no other key is constrained.

### Evidence

- **External:** OWASP XSS Prevention Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/Cross_Site_Scripting_Prevention_Cheat_Sheet.html (accessed 2026-12-18): untrusted values are HTML-entity encoded on output, and the application never inserts untrusted data into HTML syntax it does not control.
- **Repo:** `api/include/cms/api/settings_write.hpp` and `api/src/settings_write.cpp` (`TAGLINE_MAX_CODE_POINTS`, `check_text_value`, `key_refusal`); `api/include/cms/api/settings_page.hpp` and `api/src/settings_page.cpp` (`site_tagline_of`); `api/src/web.cpp` (`shell_model` sets `site_tagline` and `has_tagline`); the page model builders in `api/include/cms/api/web.hpp`, `api/include/cms/api/auth_view.hpp`, `api/include/cms/api/admin_routes.hpp`, `api/include/cms/api/generation_page.hpp`, `api/include/cms/api/page_routes.hpp` and their routes; `design/pages/layout.tsx` (the brand column); `api/templates/*.html` (generated).
- **Tests:** `api/tests/auth_pages_test.cpp` asserts a non-empty tagline renders on the sign-in page, an empty one renders no sample text, and markup is escaped as text and never raw script; `api/tests/settings_write_test.cpp` asserts the accepted tagline shapes (English, Thai, 160 code points) and the refusals (161 code points naming `site.tagline` and `160`, newline and other control characters, invalid UTF-8); `api/tests/settings_route_test.sh` asserts a written tagline renders on `/signin?lang=en`, a stored markup tagline is escaped and never raw script, a control-character tagline is 400 leaving the row unchanged, and an empty tagline is 303 and clears the header.

### Rejected

- **Meta description only.** A `<meta name="description">` is invisible to every reader on the page: the
  operator would change the setting and see nothing, and the card's intended path — a one-line site
  description appears — would not be met.
- **Leave `site.tagline` unread.** A public setting the settings service writes and no surface reads is a
  promise the catalogue cannot keep; ADR 0054 §5 records unread keys rather than offering a field whose
  edit changes nothing, and reading it is what closes the gap.

### Consequences

- Every page with the shared layout now shows the operator's tagline under the brand when the setting is
  non-empty, and shows no tagline element when the row is empty or absent; the design fixture shows the
  sample text.
- `site.tagline` is capped at 160 code points with control characters refused and invalid UTF-8 refused
  on every write, plan and apply path; a value over the cap is a named `invalid_argument` refusal, not a
  silent truncation.
- `docs/settings.md` states the rendering and the cap beside `site.name`'s sentence, the catalogue table
  is unchanged, `FEATURES.md` gains F-044 (class C) for the behaviour, and `docs/adaptive-features.md`
  records the decision in its card and ledger.


## Amendment, 2026-12-19 — AF-site.tagline-2: the tagline stays escaped text

The operator compared keeping the tagline escaped (A) against rendering it as an unescaped HTML banner (B).
Evidence: OWASP XSS Prevention Cheat Sheet (accessed 2026-12-18,
https://cheatsheetseries.owasp.org/cheatsheets/Cross_Site_Scripting_Prevention_Cheat_Sheet.html) — untrusted
values are output-encoded, and no sanitizer exists in the tree. The operator chose **A: keep escaped text**;
B would turn the public `site.tagline` value into stored XSS for every visitor. No code change: the existing
Inja autoescape in `api/src/web.cpp` and the layout slot implement A.

## Amendment, 2026-12-19 — AF-site.base_url-1: a validated origin supplies mail and canonical links

The operator compared using `site.base_url` for absolute verification links and page canonical URLs (A)
against leaving the setting unread (B), and chose **A**. Evidence: OWASP Unvalidated Redirects and Forwards
Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/Unvalidated_Redirects_and_Forwards_Cheat_Sheet.html
(accessed 2026-12-19) — an untrusted destination turns a link into a phishing open redirect; RFC 3986
https://datatracker.ietf.org/doc/html/rfc3986 defines the scheme and authority an origin consists of.

Decision: `key_refusal` accepts `site.base_url` only when empty or a bare `http://` or `https://` origin
(non-empty host, optional 1..65535 port, no path/query/fragment/userinfo, at most 255 bytes). When set,
`verification_mail` appends `Verify: <origin>/verify?token=<token>` to the body only if the stored value
still passes the same rule, and every page model gets `canonical_href = <origin><path>` plus `has_canonical`
(`render_page` emits `<link rel="canonical">` when `has_canonical` is true). Empty value adds no link and no canonical tag. Rejected: B (leave
unread — a dead setting); string concatenation without validation (open redirect/phishing and header
injection). The setting is read by code, so `implemented_settings` offers it on the settings page.


## Amendment, 2026-12-19 — AF-site.base_url-2: redirects stay fixed relative paths

The operator compared never redirecting from `site.base_url` (A) against redirecting to `site.base_url` plus a
path (B), and chose **A**. Evidence: OWASP Unvalidated Redirects and Forwards Cheat Sheet (accessed
2026-12-19, https://cheatsheetseries.owasp.org/cheatsheets/Unvalidated_Redirects_and_Forwards_Cheat_Sheet.html)
— a setting-controlled redirect is a phishing/open-redirect path and a stolen admin session can change it.
No code change: every redirect in the service uses a fixed relative path; `site.base_url` feeds only the
verification mail link and canonical page link.

## Amendment, 2026-12-19 — AF-site.contact_email-1: a validated contact address renders as a mailto link

The operator accepted **AF-site.contact_email-1** against leaving the setting unread: render the stored
contact address as an escaped `mailto:` link in the shared footer (policy, sign-in, sign-up and every
page with the shell) when it is set, and nothing when empty. Evidence: RFC 6068, The 'mailto' URI Scheme —
https://www.rfc-editor.org/info/rfc6068 (accessed 2026-12-19) — the address is a URI authority component;
OWASP XSS Prevention Cheat Sheet (accessed 2026-12-18) — untrusted values are output-encoded. Decision:
`key_refusal` accepts `site.contact_email` only when empty or a single bare address (local 1..64 bytes,
domain labels 1..63, total <= 254, ASCII letters/digits/`. _ % + -` with no leading/trailing/consecutive
dot; reject control chars, whitespace, `< > ? # & " : ; , / \`, non-ASCII). The shell model exposes
`contact_email`, `contact_href` (`mailto:` + address) and `has_contact_email`; the layout footer renders an
escaped anchor inside `when(mode, "has_contact_email")`. The setting is read by code, so
`implemented_settings` offers it. Rejected: leave unread; raw text without a link.


## Amendment, 2026-12-19 — AF-site.contact_email-2: the contact email stays escaped text

The operator chose **A: escaped text link** over raw HTML markup for `site.contact_email`. Evidence: OWASP XSS
Prevention Cheat Sheet (accessed 2026-12-18,
https://cheatsheetseries.owasp.org/cheatsheets/Cross_Site_Scripting_Prevention_Cheat_Sheet.html). Raw HTML
would parse every stored byte as page markup; any sanitizer bypass would run script for every visitor. No
code change: the footer anchor in `design/pages/layout.tsx` and Inja autoescape already render the address as
an escaped mailto link.

## Amendment, 2026-12-19 — AF-site.locale_default-1: the default locale serves requests with no preference

The operator chose **A: configured default, browser still wins**. Evidence: `docs/settings.md` declares
`site.locale_default` (text, public, hot, default `th`); RFC 9110 §12.5.4 Accept-Language —
https://www.rfc-editor.org/rfc/rfc9110.html#field.accept-language (accessed 2026-12-19). Decision:
`key_refusal` accepts only `th` or `en` for `site.locale_default` and refuses empty/other values by name;
`choose_locale` takes a trailing `default_locale = "th"` used only when neither `?lang=` nor
`Accept-Language` names a language, while those two keep priority. Every route that selects a locale reads
`site_locale_default_of(*store)`; `register_verdict_route` takes the settings store so the verdict fragment
uses the same rule. The setting is read by code, so `implemented_settings` offers it. Rejected: hardcoded
Thai (dead setting); configured default overriding the browser (ignores the visitor's own language choice).

## Amendment, 2026-12-20 — locale policy: declared locales and the English base

The operator corrected the premise: ADR 0039 makes English the main language and every other language an
added one; ADR 0056 makes locales content. The operator chose **A: declared locales + English base**, and
on 2026-12-20 confirmed the declared runtime list is the `site.locales` setting rather than the API
reading `content/locales.json` directly. It is a comma-separated tag list, default `th,en`; the same tags
`content/locales.json` carries for task statements, and the setting the catalogue already declares for a
site's languages). `site.locale_default` must be one of those tags; `key_refusal` accepts BCP-47-shaped
tags (`^[a-z]{2,3}(-[a-z0-9]{2,8})*$`) and `locale_pair_refusal` enforces membership on write and plan.
`site.locales` must include `en`, the base language. `choose_locale` serves only declared locales (query
tag or primary-prefix match, else the first matching tag in Accept-Language order, else the declared
default, else `en` when declared, else the first declared), selects another declared tag for the language
switch whose label is the language name from a tag-keyed dictionary, and treats only `th` as the Thai
dictionary; every other code uses the English base copy. `localized_title` and the admin panel use the same rule. This
supersedes the th/en-only validation in AF-site.locale_default-1. Evidence: ADR 0039, ADR 0056,
`content/locales.json` (now lists 486 world languages, English first and Thai second, so statement generation can declare any of them without waiting for an interface dictionary), `docs/settings.md`.

## Amendment, 2026-12-20 — AF-site.timezone-1: displayed dates use the configured zone

The operator chose **A: apply at startup** over leaving `site.timezone` unread. Evidence:
`docs/settings.md` declares `site.timezone` (operator, restart, default `Asia/Bangkok`); IANA Time Zone
Database — https://www.iana.org/time-zones (accessed 2026-12-20). Decision: `key_refusal` validates
`site.timezone` against `/usr/share/zoneinfo` (safe path, regular file inside the zoneinfo root, no
traversal, <= 64 bytes); the API reads the value at startup and fails loudly naming the key if the stored
value is invalid; the validated zone is captured for the progress route and passed to `read_progress`,
whose SQL formats `attempted_at`/`solved_at` with `AT TIME ZONE` in that zone. The API runtime image
installs `tzdata` so the database is present. The setting is read by code, so `implemented_settings`
offers it. Rejected: leave unread (every date UTC); hot per-request change (contradicts the catalogue's
restart class).

## Amendment, 2026-12-20 — AF-site.timezone-2: the zone applies at startup only

The operator chose **A: startup only** over applying `site.timezone` per request. The catalogue declares the
key `restart` and the settings page tells operators a restart is required; applying it live would make that
sentence false and require thread-safe timezone state across request threads. No code change: the validated
zone is captured once at startup and passed to the progress route.

## Amendment, 2026-12-20 — maintenance mode answers public pages with 503 and an escaped page

The operator chose **A: 503 maintenance page** over 302 redirect or leaving the switch unread. Evidence: RFC
9110 §15.6.4 `503 Service Unavailable` — https://www.rfc-editor.org/rfc/rfc9110.html#status.503 (accessed
2026-12-20); `docs/settings.md`. Decision: a synchronous advice checks `site.maintenance_mode` from the
snapshot; while true it answers public requests with HTTP 503, `Retry-After: 300`, and the rendered
`maintenance.html` page, exempting `/healthz`, `/metrics`, `/csp-report`, `/static/*` and requests whose
local port is the admin panel listener. The page carries `site.name` and the escaped
`site.maintenance_message` (valid UTF-8, no control characters, max 500 code points; empty allowed); a
render failure is a 500, never a placeholder. Both keys are read by code, so `implemented_settings` offers
them. Rejected: 302 redirect (crawlers cache it and monitors see success); no switch (dead setting).
