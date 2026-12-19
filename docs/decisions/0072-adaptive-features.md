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
