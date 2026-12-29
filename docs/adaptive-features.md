# Adaptive features — reviewed plan

Status: review complete 2026-12-18 · base commit `64db067` (pushed tip)
Source of truth read: `deploy/catalogue/settings.json` (113 keys), `core/include/cms/settings_defaults.hpp`,
`docs/settings.md`, `docs/decisions/0054-every-setting-says-where-it-belongs.md`, `services/api/include/cms/api/settings_catalogue.hpp`,
`FEATURES.md`, `db/schema/settings.sql`, the settings gates (`tools/check-settings.sh`, `tools/check-settings.ts`,
`tools/render-catalogue.ts`, `tools/falsify-settings-gate.sh`) and `services/api/src/settings_*.cpp`.

An **adaptive feature** is a behaviour that changes when a configuration value changes. Every candidate below is
advice only: the operator decides ON or OFF per candidate. Accepted decisions are recorded in
`docs/decisions/0072-adaptive-features.md`. No candidate is dropped because it looks bad or risky; a risky candidate
is shown with **OFF** as its advice.

## Evidence key

External sources were fetched on 2026-12-18 and are cited by tag in the cards.

| Tag | Source (URL) | Used for |
|---|---|---|
| E1 | MDN, Cache-Control — https://developer.mozilla.org/en-US/docs/Web/HTTP/Reference/Headers/Cache-Control | cache lifetime and immutability |
| E2 | MDN, Content Security Policy (CSP) — https://developer.mozilla.org/en-US/docs/Web/HTTP/Guides/CSP | CSP enforce vs report-only |
| E3 | MDN, Strict-Transport-Security — https://developer.mozilla.org/en-US/docs/Web/HTTP/Reference/Headers/Strict-Transport-Security | HSTS max-age |
| E4 | MDN, Cross-Origin Resource Sharing (CORS) — https://developer.mozilla.org/en-US/docs/Web/HTTP/Guides/CORS | CORS origin rules |
| E5 | OWASP Password Storage Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/Password_Storage_Cheat_Sheet.html | Argon2 memory and iterations |
| E6 | OWASP File Upload Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/File_Upload_Cheat_Sheet.html | upload type and size limits |
| E7 | OWASP Session Management Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/Session_Management_Cheat_Sheet.html | idle and absolute session lifetimes |
| E8 | OWASP HTTP Strict Transport Security Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/HTTP_Strict_Transport_Security_Cheat_Sheet.html | HSTS deployment caveats |
| E9 | RFC 9110, HTTP Semantics — https://www.rfc-editor.org/rfc/rfc9110.html | status codes, Retry-After, request limits |
| E10 | RFC 9111, HTTP Caching — https://www.rfc-editor.org/rfc/rfc9111.html | shared vs private caching |
| E11 | age encryption v1 — https://age-encryption.org/v1 | backup recipient key |
| E12 | OWASP Logging Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/Logging_Cheat_Sheet.html | log level and PII |
| E13 | IANA Time Zone Database — https://www.iana.org/time-zones | timezone names |
| E14 | Caddy reverse_proxy trusted_proxies — https://caddyserver.com/docs/caddyfile/directives/reverse_proxy | proxy hop trust |
| E15 | OWASP Authorization Cheat Sheet — https://cheatsheetseries.owasp.org/cheatsheets/Authorization_Cheat_Sheet.html | deny-by-default feature gates |

Repo evidence: **R1** `docs/settings.md`; **R2** `core/include/cms/settings_defaults.hpp`; **R3**
`services/api/include/cms/api/settings_catalogue.hpp` (offered-only list, ADR 0054 §6); **R4** `FEATURES.md`;
**R5** `deploy/Caddyfile` and `tools/check-deploy.sh`; **R6** `db/schema/settings.sql`;
**R7** `docs/decisions/0054-every-setting-says-where-it-belongs.md`; **R8** `docs/decisions/0064-a-learners-data-lives-as-long-as-the-account-does.md`;
**R9** `services/api/tests/settings_route_test.sh`; **R10** `services/api/src/web.cpp` and `services/api/templates/*.html`.

## Card legend

Each card is one candidate adaptive behaviour. **Advice** is advice only, never a decision. `current` states what
the tree does today. Cost is the rough change size (S: one module + test, M: several modules + a gate or live case,
L: new surface or cross-service contract). Every ON decision must ship a test for the intended path **and** a test
for the exploit/misuse path named in the card.

---

## Site and identity

### `site.name` — text · public · hot — current: read by `site_name_of` (settings page + shell model), but every template still hardcodes `CMS Learn` (R10)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.name-1 | Render the stored site name in the page `<title>`, header brand link, signin/signup, policy, tasks and admin/settings pages through the existing `shell_model` field | A: bind the already-computed `site_name` field in templates (R10; single source) — pro: one field, autoescaped by Inja; con: template pass. B: string-replace `CMS Learn` in rendered HTML — con: fragile, misses new pages, risks replacing content | intended: operator renames the site once, every page reflects it; exploit: operator sets markup/script — Inja autoescape keeps text, reject control chars and cap length (e.g. 120) so a page cannot be broken | S | **ON** · accepted 2026-12-18 (ADR 0072) |
| AF-site.name-2 | Put `site.name` in outbound mail subject and body (verification mail currently hardcodes "Your CMS Learn verification code", `services/api/src/accounts.cpp`) | A: format subject/body from the setting at send time — pro: consistent identity, no code change; con: subject header injection if the value contains CR/LF, so strip/refuse control chars. B: leave hardcoded — con: second name in the product | intended: rename applies to mail too; exploit: CRLF header injection or phishing-like name — refuse control chars, RFC 9110 (E9) field-value rule | S | **ON** · accepted 2026-12-19 (ADR 0072) |
| AF-site.name-3 | Allow raw HTML/markup in `site.name` (e.g. logo combined with the name) | A: escaped text only (see AF-1) — pro: no script execution; B: raw markup — con: public tier + stored XSS, the operator account becomes a script injection vector | exploit: `<script>` or event handler in a public setting runs for every visitor and can steal sessions; no sanitizer exists in the tree | S | **OFF** · decided 2026-12-19: keep escaped text (ADR 0072) |

### `site.tagline` — text · public · hot — current: read and rendered under the brand (AF-site.tagline-1, 2026-12-19)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.tagline-1 | Render the tagline under the brand on every page when non-empty; omit the element when empty | A: one shell-model field + empty check in the layout — pro: default empty costs nothing; con: needs a length cap and escaping. B: meta description only — pro: SEO; con: invisible to users | intended: a one-line site description appears; exploit: markup/overlong text — autoescape, cap ~160, reject control chars | S | **ON** · accepted 2026-12-19 (ADR 0072) |
| AF-site.tagline-2 | Use the tagline as an unescaped HTML banner | A: escaped text (AF-1) — safe; B: raw HTML — con: public-tier stored XSS | exploit: script in tagline executes for every anonymous visitor | S | **OFF** · decided 2026-12-19: keep escaped text (ADR 0072) |

### `site.base_url` — text · operator · hot — current: read for mail and canonical links (AF-site.base_url-1, 2026-12-19)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.base_url-1 | Use the base URL for absolute links in verification mail and canonical metadata; validate it is a bare http(s) origin (no path/query/userinfo) or refuse | A: parse with an RFC 3986/9110 origin check and append fixed paths — pro: mail links work behind a proxy; con: needs an origin parser test. B: string concat — con: open-redirect/CRLF risk | intended: verification links point at the public site; exploit: `javascript:` or attacker host in the setting turns mail links and redirects into phishing — allowlist scheme http/https, refuse userinfo/fragment, refuse value on invalid write | S | **ON** · accepted 2026-12-19 (ADR 0072) |
| AF-site.base_url-2 | Use `site.base_url` as the post-signin/post-action redirect target | A: never redirect to a setting-derived absolute URL (use fixed relative paths) — safe; B: redirect to base_url + path — con: one typo/compromise redirects every login to another origin (E9 3xx) | exploit: operator-controlled open redirect; a stolen admin session changes base_url and harvests credentials | S | **OFF** · decided 2026-12-19: fixed relative redirects only (ADR 0072) |

### `site.contact_email` — text · public · hot — current: read and rendered in the footer (AF-site.contact_email-1, 2026-12-19)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.contact_email-1 | Render a contact mailto link on the policy/signin/signup pages and footer when the value is a syntactically valid address; refuse an invalid value at write | A: strict address shape check + escaped `mailto:` link — pro: one text field; con: simple parser limits (no full RFC 5322). B: raw text — con: broken links | intended: parents/learners see a real contact; exploit: CRLF/mailto parameter injection or markup — validate shape, escape attribute, reject control chars | S | **ON** · accepted 2026-12-19 (ADR 0072) |
| AF-site.contact_email-2 | Render the value as raw HTML | A: escaped text; B: raw — con: public-tier XSS | exploit: script for every visitor | S | **OFF** · decided 2026-12-19: keep escaped text (ADR 0072) |

### `site.locale_default` — text · public · hot — current: read by every locale choice since AF-site.locale_default-1 (2026-12-19)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.locale_default-1 | Make the default locale read from the setting when the request names none; reject a locale that is not in `site.locales` and not in the dictionary | A: pass the setting into `choose_locale` and validate against the supported pair (th,en) — pro: operators can default to English; con: dictionary coverage must gate it. B: keep hardcoded Thai — con: setting unused | intended: anonymous visitor with no preference sees the operator's default; exploit: unknown locale string produces empty dictionary fallback or broken pages — validate at write and at read, fall back to th with a named refusal at write | S | **ON** · accepted 2026-12-19 (ADR 0072) |
| AF-site.locale_default-2 | Accept any locale tag and serve whatever dictionary exists | A: validate against supported locales; B: pass through — con: arbitrary tags become a route surface and broken copy | exploit: lock every anonymous page into an unsupported language (availability/UX); no security boundary crossed | S | **ON** with declared `site.locales` + English base · accepted 2026-12-20 (ADR 0072) |

### `site.locales` — text · public · hot — current: unread; dictionary is th+en only

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.locales-1 | Restrict the offered language switch and `?lang=` handling to the listed locales, requiring `locale_default` to be inside the list; reject unknown locales at write | A: parse comma list against the supported set {th,en}, dedupe, fail write on unknown/empty — pro: one authority for offered languages (R1); con: adding a language still needs content | intended: an operator can hide English or Thai; exploit: listing a locale with no dictionary yields placeholder/empty copy — only supported pairs accepted | S | **ON** |
| AF-site.locales-2 | Allow listing arbitrary locale codes and generate fallback copy | A: closed set (AF-1); B: open set — con: violates "no fallback content" invariant and ships a placeholder UI | exploit: operator lists `xx` and every label silently renders another language or empty | M | **ON** with English base + declared list (locale policy A) · accepted 2026-12-20 (ADR 0072) |

### `site.timezone` — text · operator · restart — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.timezone-1 | Read the timezone at process start (restart class) and format displayed timestamps (progress, verdict/audit views) in it; validate the name against the tz database | A: pass a validated zone to the date formatter at startup, refuse an unknown name loudly — pro: matches reload class, one startup read; con: needs a tz library already present or `tzset`. Evidence E13 | intended: displayed dates follow the school's zone; exploit: invalid zone crashes startup or silently falls back — fail at startup naming the key; no user input reaches it | S | **ON** · accepted 2026-12-20 (ADR 0072) |
| AF-site.timezone-2 | Apply the timezone per request from the setting snapshot without restart | A: startup-only (AF-1); B: hot read — con: contradicts the catalogue's `restart` class and requires thread-safe tz state | exploit: none beyond reload-class drift; con: settings page says restart but it changes live | S | **OFF** · decided 2026-12-20: startup only (ADR 0072) |

### `site.maintenance_mode` — bool · operator · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.maintenance_mode-1 | While true, answer public routes with 503 + `Retry-After` and a plain maintenance page, while `/healthz`, `/metrics` and the admin listener keep serving | A: pre-routing advice that exempts health/metrics and leaves the admin listener separate — pro: operators can still work, monitors stay honest (E9 503); con: must avoid trapping sessions; B: stop the service — con: health checks fail and admin is locked out | intended: learners see "maintenance" instead of errors during a migration; exploit: an unauthenticated bypass header or query param could skip it — no bypass; only the separate admin listener is exempt | M | **ON** · accepted 2026-12-20 (ADR 0072) |
| AF-site.maintenance_mode-2 | Return 302 to a maintenance page or refuse only writes | A: 503 for reads+writes (AF-1); B: 302 — con: crawlers cache the redirect and clients treat it as success; C: writes-only — con: stale reads during migration | exploit: none; con: misleading status codes (E9) | S | **OFF** · decided 2026-12-20: keep 503 for reads and writes (ADR 0072) |

### `site.maintenance_message` — text · public · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.maintenance_message-1 | Render the message as escaped text on the 503 maintenance page when `maintenance_mode` is on | A: escaped text with default fallback sentence when empty — pro: safe; con: none; B: raw HTML — con: public-tier XSS | intended: operator explains the window; exploit: script/HTML in a public setting — autoescape, cap length | S | **ON** · accepted 2026-12-20 (ADR 0072) |
| AF-site.maintenance_message-2 | Raw HTML message on the maintenance page | A: escaped; B: raw — con: any visitor executes operator-supplied markup | exploit: stored XSS during maintenance | S | **OFF** |

### `site.announcement` — text · public · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.announcement-1 | Render a site-wide banner on public pages when non-empty; empty hides it | A: one shell-model field + escaped text — pro: one place; con: every page needs the banner partial; B: home page only — con: misses task pages | intended: operator announces a change; exploit: markup/long text — autoescape, cap length | S | **ON** |
| AF-site.announcement-2 | Allow markup/links in the announcement | A: escaped text (AF-1); B: raw HTML — con: public-tier stored XSS | exploit: script runs for every visitor including admins | S | **OFF** |

### `site.announcement_level` — text · public · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.announcement_level-1 | Choose the banner style/ARIA role from a closed set (`info`, `warning`, `critical`); an unknown value at write is refused, and an unknown stored value falls back to `info` | A: closed enum validated at write — pro: class injection impossible; con: small enum; B: free CSS class — con: arbitrary class injection/visual spoofing | intended: severity changes colour and role; exploit: arbitrary class or markup through a class name — closed set only | S | **ON** |
| AF-site.announcement_level-2 | Treat the level as a raw CSS class name | A: closed enum; B: pass-through — con: class injection into the page shell | exploit: visually disguise a phishing banner; no script needed | S | **OFF** |

### `site.registration_open` — bool · operator · hot — current: read by `sign_up`; GET `/signup` still renders the form and the header still links it

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.registration_open-1 | Hide/disable the signup entry point and render a "registration is closed" state on GET `/signup`; keep the POST refusal already enforced in `sign_up` | A: read setting in auth routes/view and show a closed page with no form — pro: the switch is visible before trying; con: touch two templates/tests; B: keep form and refuse on submit — con: a control that lies by omission | intended: closing registration closes the visible door too; exploit: POST bypass — still refused by `sign_up` (existing live case "a closed registration refuses everyone"), and the closed GET must not leak the domain allowlist | S | **ON** |
| AF-site.registration_open-2 | Treat closed registration as an admin-approval-only invitation mode (signup allowed but always pending) | A: hard closed (AF-1); B: invitation mode — con: conflates two switches (`registration_requires_approval`) and surprises operators | exploit: applicants think they registered while the door is meant closed | S | **OFF** |

### `site.registration_domain_allowlist` — text · operator · hot — current: read by `sign_up` only; comma/space list, suffix match, empty means any domain

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.registration_domain_allowlist-1 | Also apply the allowlist to administrator-created learner accounts (`admin_actions` create-learner) | A: share one allowlist check across both creation paths — pro: one policy; con: admins cannot add an external learner unless they clear the list; B: self-signup only (current) — con: two doors, two rules | intended: a school blocks outside domains at every door; exploit: suffix matching must reject `evil-example.org` (current suffix is `.` + entry, safe) and case/whitespace must be normalized; admin path must be refused the same way | S | **ON** (advice: decide whether admins need an override) |
| AF-site.registration_domain_allowlist-2 | Match domains by substring/endsWith instead of label boundary | A: exact or dot-suffix match (current) — safe; B: plain `endsWith(entry)` — con: `example.org` matches `evilexample.org` | exploit: attacker registers `attacker-example.org` if the dot boundary is dropped | S | **OFF** |

### `site.registration_requires_approval` — bool · operator · hot — current: read by `verify_email`; signup result tells the user nothing about waiting for approval

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.registration_requires_approval-1 | Tell the newly verified learner whether they are active or waiting for approval, and show the pending state on sign-in refusal | A: bring the verified flag/message from `/verify` and `signin` notice — pro: the toggle becomes explainable; con: one message path; B: current silent pending — con: learner thinks the site is broken | intended: on/off changes the message and next step; exploit: the pending notice must not reveal the account exists when credentials are wrong (keep generic sign-in failure) | S | **ON** |
| AF-site.registration_requires_approval-2 | Auto-approve when no administrator exists | A: explicit approval only; B: auto-approve if admin table empty — con: bootstraps a silent open door on a misconfigured server | exploit: empty admin table turns any signup active without review | S | **OFF** |

### `site.registration_requires_email` — bool · operator · hot — current: read by `sign_up` and `admin_actions` create-learner

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.registration_requires_email-1 | Keep the rule consistent in the signup form (email field required vs optional) and the admin create-learner path, and skip verification token issuance when off | A: read the setting in the form/validation so the UI matches the rule; issue no token/mail when email is empty (already done in `sign_up`) — pro: one rule at both doors; con: template/model change | intended: off lets a learner register without mail and become pending/active; exploit: empty email on the admin path must not create an unverified active account; verify_email path must not accept a token for a learner without an address | S | **ON** |
| AF-site.registration_requires_email-2 | Make email optional while still treating an empty email as verified | A: empty remains its own state, approval still applies if required (AF-1); B: set `email_verified_at=now()` for empty email — con: conflates "no address" with "verified address" and breaks approval's precondition | exploit: bypasses the verified-before-approval invariant | S | **OFF** |

### `site.retention_notice` — text · public · hot — current: read by policy page and signup page; ADR 0064 fixes the rule

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-site.retention_notice-1 | Show the same notice at account closure and in the closed-account confirmation (administrator side), so the promise is visible where it is performed | A: reuse `retention_notice_of` in the panel close-account section — pro: one sentence everywhere (R8); con: admin panel template change | intended: the school's wording covers signup, policy and deletion; exploit: markup in a public setting — autoescape; do not let an empty value silently hide the notice (fall back to the declared default) | S | **ON** |
| AF-site.retention_notice-2 | Allow an empty notice (removes the sentence) | A: empty falls back to the declared default; B: empty renders nothing — con: a school can erase the legally relevant notice and the pages disagree with ADR 0064 | exploit: none technical; con: compliance promise disappears | S | **OFF** |

---

## Brand and navigation

### `brand.logo_light` / `brand.logo_dark` — text · public · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-brand.logo_light-1 | Render the light/dark logo in the header with a theme-aware picture element, falling back to the default asset when empty | A: use the setting only as a same-origin path under the static root (validated, no `..`, no scheme) — pro: no external tracking; con: operators cannot use an external CDN URL; B: allow any https URL — con: third-party request leaks every visitor's IP and breaks CSP | intended: a school swaps its mark; exploit: `javascript:`/external beacon path — accept only `/`-rooted safe paths, serve `<img>` not inline HTML | S | **ON** |
| AF-brand.logo_dark-1 | Same as above for the dark-theme variant; when the theme is auto, both are used | A: same validation as light; B: same URL for both — con: dark mode unreadable | intended: correct mark per theme; exploit: same as light | S | **ON** |
| AF-brand.logo-inline | Inline the logo SVG from the setting into the page | A: `<img src>` (AF-1) — safe; B: inline SVG markup — con: SVG script/event handlers execute in page origin, public-tier stored XSS | exploit: `<svg onload=...>` runs for every visitor | S | **OFF** |

### `brand.favicon` — text · public · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-brand.favicon-1 | Use the setting as the `<link rel="icon">` href; same-origin path validation; fall back to `/static/favicon.svg` | A: validated path — pro: one asset swap; B: raw href — con: `javascript:` or external beacon | intended: tab icon follows the brand; exploit: external URL tracking or scheme abuse — allowlist same-origin `/` paths only | S | **ON** |

### `brand.color_primary` / `brand.color_accent` — text · public · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-brand.color_primary-1 | Expose the colour as CSS custom properties on the page root (`--color-primary`, `--color-accent`), with strict `#rrggbb` validation and a computed contrast check at write | A: inject a validated hex into a `<style>` custom-property block — pro: tokens still own the rest (one palette); con: contrast can fall below the project's floor, so warn/refuse low-contrast pairs; B: free-form CSS value — con: `url(...)`/expression injection | intended: a school uses its own brand colour; exploit: CSS injection through a malformed colour, or unreadable UI from a low-contrast colour — accept only `#[0-9a-fA-F]{6}` and refuse a value whose contrast against the surface fails the floor | S | **ON** |
| AF-brand.color_accent-1 | Same for the accent colour | A: same validation and contrast check; B: skip contrast check — con: accent on buttons can become invisible | intended: accent theming; exploit: CSS injection/low contrast | S | **ON** |
| AF-brand.color-raw | Treat the colour setting as arbitrary CSS text appended to a style block | A: validated hex (AF-1); B: raw CSS — con: full page CSS injection through an operator setting | exploit: hide login forms or overlay phishing UI on every page | S | **OFF** |

### `brand.theme` — text · public · hot — current: unread; templates set `data-theme="cms"`

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-brand.theme-1 | Set the root `data-theme` from a closed set (`auto`, `light`, `dark`); unknown values fall back to `auto` | A: closed enum + set `data-theme` and the light/dark logo — pro: one token layer; con: needs a CSS branch for auto; B: free string — con: arbitrary attribute injection | intended: operator forces light or dark or follows the OS; exploit: attribute breakout through quotes — enum only, so impossible | S | **ON** |
| AF-brand.theme-2 | Pass the value straight into the `data-theme` attribute | A: closed enum; B: pass-through — con: template attribute injection if escaping ever regresses; violates closed vocabulary | exploit: reflected/stored attribute injection | S | **OFF** |

### `brand.font_heading` / `brand.font_body` — text · public · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-brand.font_heading-1 | Choose heading/body font stacks from the bundled families through a closed vocabulary (e.g. `sans`, `serif`, `mono`); no external font fetch | A: closed enum mapped to the bundled stacks in `tokens.css` — pro: Thai coverage and licence invariants hold, no third-party request; con: operators cannot add a font at runtime; B: free CSS family — con: missing Thai coverage and external fetch; C: allow `@import` URL — con: CSP/tracking | intended: school picks a different bundled style; exploit: CSS injection or external font fingerprinting — closed set only | S | **ON** |
| AF-brand.font_body-1 | Same for the body font | A: closed enum; B: raw family — con: Thai fallback drift (Thai mono rule) | intended: body type follows the choice; exploit: as above | S | **ON** |
| AF-brand.font_url | Load a font from an operator-supplied URL | A: bundled only; B: remote `@font-face` URL — con: leak of every visitor, licence exposure, CSP break | exploit: tracking pixel/font fingerprint and CSP bypass | M | **OFF** |

### `brand.footer_text` — text · public · hot — current: unread; footer is the fixed notice word

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-brand.footer_text-1 | Render the operator footer line in the shell footer when non-empty; fall back to the existing notice when empty | A: escaped text in `shell_model`/layout — pro: one shell field; con: cap length; B: append to notice — con: duplicated sentences | intended: a school adds its legal/footer line; exploit: markup/long text — autoescape + cap | S | **ON** |
| AF-brand.footer_text-2 | Render raw HTML footer | A: escaped; B: raw — con: public-tier stored XSS | exploit: script in every footer | S | **OFF** |

### `nav.items` — text · public · hot — current: unread; header nav is hardcoded (Curriculum, All tasks, Sign in; R10)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-nav.items-1 | Build the header navigation from `label:path` pairs where `path` is drawn from a closed route set (`/`, `/tasks`, `/progress`, `/settings`); reject unknown routes and off-site URLs at write | A: closed route map + label text — pro: operator reorders/renames nav without code, cannot link off-site (R1); con: new route needs a code entry; B: allow arbitrary paths — con: open redirect/phishing link in the site chrome | intended: a school hides or reorders a nav entry; exploit: `label:https://evil.test` turns the site header into a redirect — closed set only; reject control chars/duplicates | S | **ON** |
| AF-nav.items-2 | Allow arbitrary absolute URLs or `javascript:` in nav targets | A: closed route set (AF-1); B: free path — con: off-site link or script URL in the main chrome | exploit: phishing/redirect from every page | S | **OFF** |

### `nav.hidden_items` — text · public · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-nav.hidden_items-1 | Hide the named nav item ids from the header navigation; validate ids against the closed set and never allow hiding the route a user needs to recover (curriculum/sign in) | A: filter the closed nav list by id — pro: pairs with `nav.items`; con: hidden is not refused — the route still answers; B: also 404 the route — con: hiding a nav link must not become an authorization control (R1 feature-switch rule) | intended: a school hides an irrelevant link; exploit: operator hides Sign in/Curriculum and locks learners out of navigation — refuse hiding essential routes; direct URLs still work | S | **ON** |
| AF-nav.hidden_items-2 | Treat a hidden nav item as a disabled route (404) | A: hide only (AF-1); B: 404 — con: hides a feature without a capability check; feature switches own refusal | exploit: operator cannot see but a bookmarked URL still 404s — confusing; no security gain | S | **OFF** |

---

## UI and behaviour

### `ui.page_size` — int · operator · hot — current: unread; `/tasks` lists every task

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.page_size-1 | Paginate the `/tasks` list at N items per page (default 25) with a page query parameter; clamp N to a small range (e.g. 5–100) at read and refuse invalid writes | A: LIMIT/OFFSET or keyset paging with a clamped N — pro: large banks stay usable; con: offset paging needs a stable order; B: no cap — con: one setting can turn every list request into a full-table dump (DoS) | intended: operator tunes list length; exploit: `page_size=100000000` or negative/zero causing a huge query or division error — clamp at read, refuse at write; bound `page` too | M | **ON** |
| AF-ui.page_size-2 | Apply the page size only to the template after fetching all rows | A: query-level limit (AF-1); B: fetch all + slice — con: the memory/DB cost the setting exists to bound stays unbounded | exploit: performance degradation with a huge bank | S | **OFF** |

### `ui.editor_theme` — text · public · hot — current: unread; editor island defaults to light

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.editor_theme-1 | Pass the theme (closed set `light`/`dark`) to the CodeMirror island and apply the matching editor theme | A: closed enum in `web/island/editor.ts` from a data attribute — pro: one island; con: needs a rebuild gate; B: free string — con: invalid theme breaks editor | intended: dark site gets a dark editor; exploit: attribute/CSS injection through a free value — enum only | S | **ON** |
| AF-ui.editor_theme-2 | Load an arbitrary editor CSS theme URL | A: closed enum (AF-1); B: URL — con: external asset/CSP/tracking | exploit: remote stylesheet and IP leak | S | **OFF** |

### `ui.editor_font_size` — int · operator · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.editor_font_size-1 | Set the editor font size in pixels through a validated integer clamp (e.g. 10–24) at read and write | A: clamp + CSS custom property on the editor container — pro: accessibility/readability; con: tiny numeric; B: raw interpolation into CSS — con: style injection if the value is ever free text | intended: operator sizes the code editor; exploit: enormous/negative value breaks layout or `px` injection — integer clamp only | S | **ON** |
| AF-ui.editor_font_size-2 | Write the number straight into the inline style | A: clamped custom property; B: raw — con: injection surface when the type check is bypassed | exploit: layout takeover/phishing overlay | S | **OFF** |

### `ui.show_leaderboard` — bool · public · hot — current: unread; no leaderboard surface exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.show_leaderboard-1 | Read the switch now and 404 the leaderboard route/entry when off | A: wire only when a leaderboard route ships (no route now) — con: wiring a switch for a route that does not exist is a promise nobody keeps (R1); B: build a placeholder leaderboard page — con: violates "never render placeholder" | intended (future): hide the leaderboard; exploit: a hidden leaderboard that still leaks other learners' handles/scores via direct URL if the route exists but ignores the switch | S | **OFF** (advice: defer until the surface exists) |
| AF-ui.show_leaderboard-2 | Build the leaderboard surface now behind the switch | A: defer (AF-1); B: build now — con: new product surface and privacy decision out of scope | exploit: publishing minors' rankings without an operator decision | L | **OFF** |

### `ui.show_scores_during_contest` — bool · operator · hot — current: unread; no contest surface exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.show_scores_during_contest-1 | Hide live scores while a contest is running when false; default false is the safe choice | A: defer until a contest scoring surface exists — con: no surface to hide; B: build a placeholder score page — con: placeholder | intended (future): freeze standings during a contest; exploit: leaking scores through a second route or stream when the flag is off — any future route must share the one check | S | **OFF** (defer until the contest surface exists) |
| AF-ui.show_scores_during_contest-2 | Allow showing live scores (turn the switch on by default) | A: keep default false; B: flip default — con: spoils contest integrity on every install | exploit: a contestant learns others' scores mid-contest | S | **OFF** |

### `ui.show_hints` — bool · public · hot — current: unread; hints are planned (ADR 0012) but not built

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.show_hints-1 | Read the switch in the task view when hints exist | A: defer until the hint surface ships — con: no hint content/route exists; B: add a hint toggle now — con: placeholder | intended (future): a teacher disables hints; exploit: hint data served by a route that ignores the switch | S | **OFF** (defer until hints ship) |
| AF-ui.show_hints-2 | Add a "show hints" control with no hint data | A: defer; B: placeholder — con: violates no-placeholder invariant | exploit: none; con: a dead control | S | **OFF** |

### `ui.solutions_visible_after` — text · operator · hot — current: unread; no solution/editorial surface exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.solutions_visible_after-1 | Control when a solution/editorial becomes visible (`accept`, `after_deadline`, `never`) with a closed vocabulary | A: defer until a solution surface ships; B: build a solution viewer now — con: new content surface | intended (future): solutions unlock after acceptance; exploit: a learner reads the editorial before accepting by calling the viewer route directly — the check must live in the data query, not only the template | M | **OFF** (defer until the surface exists) |
| AF-ui.solutions_visible_after-2 | Render solutions unconditionally to signed-in learners | A: gate in the query; B: unconditional — con: spoils every task | exploit: copy solutions to solve the bank | M | **OFF** |

### `ui.timer_visible` — bool · public · hot — current: unread; no contest timer exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.timer_visible-1 | Show the contest countdown only when a contest route exists | A: defer — con: no timer surface; B: placeholder timer — con: placeholder | intended (future): hide the timer for untimed practice; exploit: a client-side timer is advisory and can be bypassed; server must still enforce the deadline | S | **OFF** (defer until the contest surface exists) |
| AF-ui.timer_visible-2 | Enforce the deadline from the switch on the client only | A: server-enforced deadline + optional display; B: client-only — con: timing bypass | exploit: disable JS to gain extra time | S | **OFF** |

### `ui.excerpt_length` — int · operator · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-ui.excerpt_length-1 | Truncate task list excerpts to N characters (UTF-8/codepoint-safe, word-safe for Thai) with a clamp (e.g. 80–1000) | A: codepoint-safe truncation helper + clamp — pro: list density control; con: naive `substr` splits a Thai cluster — use the existing label/UTF-8 helpers or a grapheme-safe cut; B: byte cut — con: mojibake | intended: operator changes excerpt density; exploit: negative/huge value causes empty text or memory use — clamp at read/write; never cut inside markup | S | **ON** |
| AF-ui.excerpt_length-2 | Truncate already-rendered HTML with a byte slice | A: truncate source text before rendering (AF-1); B: slice rendered HTML — con: breaks tags/attributes and can create XSS-like fragments | exploit: broken markup/injection through a cut attribute | S | **OFF** |

---

## Content and assets

### `content.max_upload_bytes` — int · operator · hot — current: unread; no upload route exists in the api

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-content.max_upload_bytes-1 | Enforce the maximum request/upload size at the api boundary (and reuse the same check for future image/task uploads) with a clamp and 413 response | A: pre-routing body-size check against both `http.max_body_bytes` and this key, returning 413 (E9/E6) — pro: DoS bound; con: two limits need one owner; B: rely on the proxy only — con: the api is reachable on the internal network too | intended: operator sets an upload cap; exploit: stream a body larger than the cap to exhaust memory/disk — reject early by Content-Length and streaming count; negative/huge value must be refused | S | **ON** (when the first upload surface lands; until then it bounds nothing) |
| AF-content.max_upload_bytes-2 | Accept any body and check after buffering | A: early reject (AF-1); B: buffer then check — con: the DoS happens before the check | exploit: memory exhaustion | S | **OFF** |

### `content.allowed_image_types` — text · operator · hot — current: unread; no image upload route exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-content.allowed_image_types-1 | Validate uploads against this MIME allowlist **plus** content sniffing/decoding; default includes SVG which is active content | A: raster-only allowlist for untrusted uploaders (png/jpeg/webp) and never trust the header; decode/re-encode; treat SVG as untrusted XML or disallow — evidence E6; B: honour the full default list including SVG — con: SVG can carry script, served same-origin if not sanitized | intended: operator restricts types; exploit: upload an SVG/HTML polyglot or a file with a spoofed Content-Type served with a sniffable type — sniff magic bytes, serve with `Content-Disposition: attachment`/`nosniff` or from a separate origin; reject unknown | M | **OFF** (advice: do not enable the default SVG entry without sanitising; revisit when uploads exist) |
| AF-content.allowed_image_types-2 | Trust the client-supplied Content-Type and extension | A: sniff + decode (AF-1); B: trust declared type — con: stored XSS/polyglot | exploit: upload HTML/SVG as `image/png` and get it served from the site origin | S | **OFF** |

### `content.image_max_dimension` — int · operator · hot — current: unread; no upload route exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-content.image_max_dimension-1 | Reject or downscale an image whose width/height exceeds N (clamped) at upload processing | A: decode dimensions, refuse/downscale — pro: bounded decoder memory (E6); B: no check — con: decompression bomb | exploit: a tiny compressed 100000x100000 PNG expands to gigabytes when decoded — check dimensions from the header before full decode | M | **OFF** (defer until uploads exist; include in the same step if ON) |
| AF-content.image_max_dimension-2 | Let the image decoder allocate first and check after | A: header check first (AF-1); B: decode-then-check — con: bomb already consumed memory | exploit: decompression bomb | S | **OFF** |

### `content.image_quality` — int · operator · hot — current: unread; no re-encode pipeline exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-content.image_quality-1 | Use the quality value (clamp 1–100) when re-encoding uploaded images | A: validated clamp passed to the encoder — pro: one knob; B: raw value — con: invalid/zero causes encoder errors | intended: operator trades size/quality; exploit: parallel re-encodes are CPU-expensive — reuse the upload size/time budget | S | **OFF** (defer until uploads exist) |
| AF-content.image_quality-2 | Re-encode on every request instead of once at upload | A: at upload (AF-1); B: per request — con: CPU DoS | exploit: request a large image repeatedly | S | **OFF** |

### `content.slug_pattern` — text · operator · hot — current: unread; content slugs are validated by the content gate with a fixed schema

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-content.slug_pattern-1 | Validate task/route slugs at the authoring/seeder boundary with this regex (anchored full match), refusing a pattern that is invalid or contains nested quantifiers | A: use a linear-time matcher (or validate the pattern shape and cap length; avoid std::regex on untrusted patterns) — pro: operator controls slug rules; con: runtime-provided regex is a ReDoS vector; B: fixed schema/pattern — con: setting stays unread | intended: a deployment changes allowed slugs (e.g. allow underscore); exploit: operator sets `(a+)+$` and a slug submission hangs a request/worker — validate the pattern at write (length/construct allowlist) and cap input length; fail loudly on invalid regex | M | **ON** (advice: ship with a safe pattern validator; do not use an unbounded backtracking matcher) |
| AF-content.slug_pattern-2 | Compile the stored regex directly with `std::regex` against any user-supplied slug | A: safe matcher + pre-validated pattern (AF-1); B: direct compile — con: catastrophic backtracking | exploit: ReDoS on the admin/API thread | S | **OFF** |

### `content.markdown_enabled` — bool · operator · hot — current: unread; task statements are rendered as HTML-escaped text

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-content.markdown_enabled-1 | Render task statements as Markdown when true (headings, code, math placeholders) and as plain escaped text when false, through a sanitising parser | A: a CommonMark parser with HTML disabled + escaping — pro: readable statements; con: a new dependency and a new XSS surface, hard to prove safe in C++; B: keep plain escaped text — con: no Markdown formatting; C: raw HTML allowed — con: stored XSS | intended: setters write Markdown; exploit: `<script>`/raw HTML or a Markdown link with `javascript:` — HTML disabled, links allowlisted http/https, feed the parser only after escaping | L | **OFF** (advice: do not enable until a vetted parser + sanitizer test exists) |
| AF-content.markdown_enabled-2 | Enable raw HTML inside Markdown | A: No (sanitized CommonMark only); B: raw HTML — con: stored XSS from any task author | exploit: script runs in every learner's browser from a published statement | M | **OFF** |

### `content.assets_path` — text · public · hot — current: unread; `/static/(.*)` serves files from the static root

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-content.assets_path-1 | Serve immutable content-addressed public assets under this path prefix, replacing/augmenting the fixed `/static` prefix | A: validate the prefix is one rooted path segment (no `..`, no scheme, no `//`) and normalize before file lookup — pro: public objects reachable under one operator path (R1); con: must keep the existing static route for app assets; B: fixed `/cdn` — con: setting unread | intended: deployment chooses the asset prefix; exploit: `/../` traversal or prefix confusion reads arbitrary files — normalize and assert inside the static root (existing `is_inside` helper), refuse unsafe prefix at write | M | **ON** |
| AF-content.assets_path-2 | Concatenate the setting path with an object key without normalization | A: normalized root check (AF-1); B: raw concat — con: path traversal reads secrets/other files | exploit: `GET /cdn/../../etc/passwd` | S | **OFF** |

### `content.assets_cache_seconds` — int · operator · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-content.assets_cache_seconds-1 | Set `Cache-Control: public, max-age=N, immutable` on content-addressed assets; clamp to a non-negative range and refuse negative values | A: header from the setting for immutable object paths only (E1/E10); pro: one cache lifetime; con: long cache needs content-addressed keys (already true per R1); B: fixed 31536000 — con: unread | intended: operator tunes the long cache; exploit: negative/overflow value produces malformed header or no caching — clamp/validate; never apply immutable to user-specific or mutable responses | S | **ON** |
| AF-content.assets_cache_seconds-2 | Apply the max-age to every response including authenticated pages | A: assets only (AF-1); B: all responses — con: one browser caches a signed-in page and serves it after sign-out (shared-cache leak) | exploit: session/content disclosure from a cached private page | S | **OFF** |

---

## Storage

### `storage.endpoint` — text · operator · restart — current: unread; object store endpoint comes from host config/environment

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-storage.endpoint-1 | Read the endpoint at process start (restart class) instead of the environment, so an operator changes it from the panel | A: startup read + fail loudly on malformed URL — pro: one settings source; con: the object store holds task bytes, and an operator-writable endpoint can redirect writes/reads to another store; R1 says settings may change behaviour not identity — this is closer to provenance; B: keep it in host config — con: setting unread | intended: repoint the store to a moved service; exploit: a compromised admin session changes the endpoint to an attacker server, newly published task bytes go there (and private object reads leak) — restrict to explicit https/internal host validation, audit, and treat as deployment config; the safer answer is OFF | M | **OFF** (advice: keep the endpoint in deployment config; catalogue it as deployment-scoped per ADR 0054) |
| AF-storage.endpoint-2 | Hot-read the endpoint per request without restart | A: startup only, if ever; B: hot — con: contradicts reload class and mid-flight split reads | exploit: same as above, easier to flip | S | **OFF** |

### `storage.region` — text · operator · restart — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-storage.region-1 | Read the signing region at startup alongside the endpoint | A: startup read validated against a small shape — pro: configurable store; con: same provenance concern as endpoint; B: keep deployment config — con: unread | intended: point at a regional store; exploit: wrong region breaks signing or sends requests to an unexpected regional endpoint — validation and restart only | S | **OFF** (advice: deployment-scoped) |
| AF-storage.region-2 | Hot-read the region | A: startup only; B: hot — con: mismatched signing mid-session | exploit: corrupt object signatures | S | **OFF** |

### `storage.bucket_public` — text · operator · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-storage.bucket_public-1 | Read the public bucket name from settings for public object reads | A: validate the bucket name shape and read at startup or snapshot — pro: matches catalogue; con: if the value names the private bucket (or a typo), public routes start reading private objects or fail; B: keep it in deployment config — con: unread | intended: deployment renames the public bucket; exploit: operator sets it to the private bucket and `/assets` serves private task/test data — enforce separate bucket invariants or keep deployment-scoped; safer OFF | M | **OFF** (advice: deployment-scoped; if ON, add a guard that public and private bucket names differ and a live test) |
| AF-storage.bucket_public-2 | Hot-swap the bucket per request | A: startup/config only; B: hot — con: two concurrent requests can read from different buckets | exploit: a brief window exposes the private bucket | S | **OFF** |

### `storage.bucket_private` — text · operator · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-storage.bucket_private-1 | Read the private bucket name from settings for capability-checked object reads | A: startup/config only with the same != public guard; B: deployment config — con: unread | intended: rename the private bucket; exploit: pointing it at a public/bucket or attacker bucket redirects private object reads — same guard as above; safer OFF | M | **OFF** (advice: deployment-scoped) |
| AF-storage.bucket_private-2 | Serve private objects by redirect to a bucket URL when configured | A: stream through the api (current design per `storage.presign_ttl_seconds` note in R1); B: redirect — con: bypasses capability checks if the bucket is public | exploit: unauthenticated private object access | S | **OFF** |

### `storage.key_prefix` — text · operator · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-storage.key_prefix-1 | Prefix every object key with this value, normalized (no leading slash, no `..`, single segment or slash-separated safe segments) | A: normalized prefix applied to all put/get/delete — pro: multiple deployments can share one bucket; con: keys must stay inside the prefix on reads too; B: deployment config — con: unread | intended: share a bucket between installs; exploit: `../` prefix or a prefix collision reads/writes another deployment's objects — reject unsafe shape, verify resolved key starts with the prefix | M | **ON** (advice: only with one shared helper and a traversal test) |
| AF-storage.key_prefix-2 | Prefix only writes, not reads | A: one helper for both (AF-1); B: write-only — con: existing objects become unreadable and prefix confusion possible | exploit: read outside the prefix | S | **OFF** |

### `storage.path_style` — bool · operator · restart — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-storage.path_style-1 | Choose path-style vs virtual-hosted bucket addressing at store client construction (restart) | A: startup read passed into the client — pro: works with SeaweedFS and S3-compatible stores; con: needs client construction test; B: keep deployment config — con: unread | intended: switch store addressing; exploit: virtual-host style with an internal endpoint can resolve an unexpected host (SSRF/DNS) — validate endpoint and allow only the two documented styles | S | **OFF** (advice: deployment-scoped with endpoint) |
| AF-storage.path_style-2 | Change addressing per request from the snapshot | A: startup only; B: hot — con: contradicts restart class | exploit: none beyond reload drift | S | **OFF** |

### `storage.object_max_bytes` — int · operator · hot — current: unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-storage.object_max_bytes-1 | Enforce the maximum object size on object writes (task bytes, uploads) and refuse larger bodies before storage | A: check Content-Length + streaming byte count and cap at read — pro: disk/memory bound; con: must align with `content.max_upload_bytes`; B: trust the store — con: unbounded writes | intended: operator caps object size; exploit: stream an oversized body to fill disk or memory — count bytes, abort early, refuse negative/zero | S | **ON** |
| AF-storage.object_max_bytes-2 | Check the size only after reading the whole body into memory | A: early bounded read (AF-1); B: buffer then check — con: memory DoS | exploit: large body exhausts memory | S | **OFF** |

### `storage.presign_ttl_seconds` — int · operator · hot — default 0; current unread; R1 explicitly says 0 means never mint and a presigned URL is a bearer token

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-storage.presign_ttl_seconds-1 | When > 0, mint presigned GET URLs for private objects with that TTL | A: keep 0/no presign (current design, R1) — pro: private objects stay behind capability checks; B: mint presigned URLs — con: a bearer URL works for anyone holding it outside every capability check, and leaks through referrer/logs/history | intended (claimed): offload streaming; exploit: share the URL with anyone, or a browser history/referer leak exposes a private task/test file after sign-out; a long TTL widens the window — if ever enabled, cap TTL (minutes), never include secrets in logs, prefer streaming through the api | M | **OFF** (advice: keep streaming through the api; this is the documented risky path) |
| AF-storage.presign_ttl_seconds-2 | Default the TTL to a long value so assets load directly | A: 0 + streaming; B: long TTL — con: bearer token effectively permanent | exploit: permanent unauthenticated access to private objects | S | **OFF** |

---

## Judge

### `judge.cpp_standard` — text · operator · hot — current: read by the judge worker; per-task override exists (R4 F-022)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.cpp_standard-1 | Keep the existing site default + per-task override; add an explicit write validation against the supported standard list and a test that an unknown stored value is refused by name | A: validate at write and at resolve (already resolves + refuses by name; add the write-side check so the panel cannot store a dead value) — pro: no silent fallback (R1/R4); con: small; B: leave as-is — con: panel can store an unsupported dialect that only the judge refuses later | intended: operator changes the site dialect; exploit: a dialect string is passed to the compiler command line — validate against the closed list so no flag/argument injection is possible | S | **ON** |
| AF-judge.cpp_standard-2 | Pass the stored text directly into the compiler argv without a closed-list check | A: closed list (AF-1); B: raw text — con: an operator-set value like `gnu++17 -w` or a shell metacharacter becomes an argument injection | exploit: operator-writable setting injects compiler flags and weakens judging or executes through a shell if any path uses one | S | **OFF** |

### `judge.verdict_detail` — int · operator · hot — current: read by judge; per-task override; values 1–4, outside refused by name (R1)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.verdict_detail-1 | Keep 1–4 with the existing refusal; add a write-side range validation so the panel rejects an out-of-range value immediately | A: validate 1..4 at write as well as resolve — pro: one visible rule; con: small; B: resolve-only — con: a bad value is accepted then refused at judging time | intended: operator chooses how much detail a verdict shows; exploit: level 4 exposes hidden test data to a learner (the documented risk in R1) — the default 3 and the refusal of out-of-range values stay; a page test must show level 4 data comes only from the stored verdict of that learner | S | **ON** |
| AF-judge.verdict_detail-2 | Allow level 4 by default so learners see expected/actual | A: default 3 (R1); B: default 4 — con: hands out hidden case data | exploit: harvest the hidden test bank from verdicts | S | **OFF** |

### `judge.enabled` — bool · operator · hot — default true; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.enabled-1 | When false, refuse new submissions with a clear 503/closed message and have the judge worker stop claiming jobs (leave queued rows untouched); when true, normal flow | A: read in the submit route and the worker claim query — pro: a real maintenance switch for the judge; con: must not lose queued submissions; B: only hide the submit button — con: direct POST still queues work and workers still claim it | intended: operator stops judging during maintenance; exploit: queue grows unbounded while off if the submit route still accepts (must refuse before insert); turning it off must not mark queued submissions failed | M | **ON** |
| AF-judge.enabled-2 | Treat disabled as "auto-accept" or fail queued submissions | A: refuse and pause (AF-1); B: auto-accept — con: false verdicts written | exploit: learners submit while disabled and receive accepted | S | **OFF** |

### `judge.concurrency` — int · operator · restart — default 4; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.concurrency-1 | Set the number of concurrent judge workers at process start (restart class), clamped to a safe range (e.g. 1–32) | A: startup read + clamp — pro: matches reload class; con: container CPU/memory must back the number; B: fixed constant — con: unread | intended: a bigger host runs more workers; exploit: an operator sets 10000 and exhausts CPU/memory/process table — clamp to a configured maximum and log the effective value; no user input | S | **ON** |
| AF-judge.concurrency-2 | Resize the worker pool hot on each snapshot | A: startup-only (AF-1); B: hot resize — con: contradicts restart class and leaks/races workers | exploit: worker exhaustion during a resize | M | **OFF** |

### `judge.time_limit_ms` — int · operator · hot — current: read by `task_plan.cpp` as the default task time limit

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.time_limit_ms-1 | Use the setting as the default for new task drafts while keeping per-task overrides authoritative, with a clamp at read/write | A: default fallback + clamp (existing reader, add bounds) — pro: task limits are data (R4 F-006); con: small; B: apply it to every task at judge time — con: overrides ignored, historical tasks change meaning | intended: operator changes the default for new tasks; exploit: a huge limit lets a slow solution hold the worker (worker slot DoS) — clamp to a maximum, and per-task values remain validated | S | **ON** |
| AF-judge.time_limit_ms-2 | Apply the site value to every run, ignoring per-task limits | A: default only (AF-1); B: global override — con: breaks per-task judging and certificates | exploit: one submission runs for hours, blocking the queue | S | **OFF** |

### `judge.wall_limit_ms` — int · operator · hot — default 10000; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.wall_limit_ms-1 | Enforce a wall-clock cap around each run (including compile or the whole execution) with a clamp, killing the sandbox at the cap | A: read the setting in the judge supervisor/run path and pass it to the existing SIGTERM to SIGKILL escalation — pro: one knob for a hung program; con: must be >= time limit + overhead or a valid program is killed | intended: operator bounds a runaway process; exploit: a program that sleeps/blocks is killed at the wall cap (already supervisor's job); a wall limit below the per-case time limit kills valid solutions — clamp and validate the wall limit is at least the time limit plus overhead | S | **ON** |
| AF-judge.wall_limit_ms-2 | Allow 0/unlimited to mean no wall cap | A: positive bounded cap (AF-1); B: 0 = unlimited — con: a hung program pins a worker forever | exploit: resource exhaustion by one submission | S | **OFF** |

### `judge.memory_bytes` / `judge.memory_reserved_bytes` — int · operator · hot — current: read by `task_plan.cpp` as task defaults

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.memory_bytes-1 | Use as the default "used" memory limit for new task drafts with bounds (and keep per-task fields authoritative) | A: default + clamp; B: global override — con: breaks per-task memory contract (R4 F-059 two limits) | intended: operator changes the default; exploit: a huge limit lets a program consume host memory (OOM) — clamp to host budget; memory_limit must stay below reserved limit | S | **ON** |
| AF-judge.memory_reserved_bytes-1 | Same for the reserved-memory default, validating it is >= the used limit | A: default + cross-field validation — pro: two-limit invariant survives; con: small; B: independent — con: reserved < used makes cgroup limits inconsistent | exploit: contradictory limits lead to unpredictable OOM/refusals | S | **ON** |
| AF-judge.memory-global | Apply one memory cap to every task at judge time, ignoring task data | A: defaults only; B: global — con: contradicts task-scoped fields (R4 F-059) | exploit: a hard task fails under a low global cap | S | **OFF** |

### `judge.stack_bytes` — int · operator · hot — default 67108864; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.stack_bytes-1 | Pass the stack rlimit to the sandboxed child at run time, clamped | A: read in the supervisor/run invocation, set RLIMIT_STACK — pro: deep recursion stays bounded; con: too small kills legitimate recursion (must be a documented floor) | intended: operator tunes recursion depth; exploit: an enormous value lets a recursive program exhaust memory/segfault the runner — clamp inside the sandbox memory limit; a tiny value breaks valid solutions — refuse below a floor | S | **ON** |
| AF-judge.stack_bytes-2 | Use the value without a clamp | A: clamp (AF-1); B: raw — con: unlimited/negative rlimit | exploit: recursion/pthread stack exhaustion on the judge host | S | **OFF** |

### `judge.disk_bytes` — int · operator · hot — default 67108864; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.disk_bytes-1 | Enforce the sandbox writable-disk cap (tmpfs/quota) at run time, clamped | A: pass to the isolate invocation/quota — pro: stops a submission filling the host disk; con: must cover compiler outputs too | intended: operator bounds disk use; exploit: a program writes until the host filesystem fills — cap enforced by the sandbox, not by a post-run check | S | **ON** |
| AF-judge.disk_bytes-2 | Enforce after the run by measuring output size | A: runtime quota (AF-1); B: post-run check — con: the disk fills before the check | exploit: disk-fill DoS | S | **OFF** |

### `judge.process_limit` — int · operator · hot — default 32; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.process_limit-1 | Enforce the process/thread count limit (RLIMIT_NPROC/cgroup pids.max) per sandbox run, clamped | A: pass to the isolate supervisor — pro: fork-bomb protection (R4 F-025); con: too low breaks legitimate threads — floor + clamp | intended: operator tunes the process cap; exploit: a fork bomb spawns children until the host dies — the cap must be enforced at run time and the existing fork-bomb test must still pass at the minimum | S | **ON** |
| AF-judge.process_limit-2 | Allow 0/unlimited | A: bounded cap (AF-1); B: 0 = no limit — con: fork bomb | exploit: fork-bomb a judge host | S | **OFF** |

### `judge.compile_timeout_ms` — int · operator · hot — default 20000; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.compile_timeout_ms-1 | Enforce the compile timeout around the compiler invocation (kill process group at the cap), clamped | A: read in the judge run/compile path — pro: stops a pathological template compile; con: large C++ programs can be slow — floor + clamp | intended: operator adjusts compile budget; exploit: a template-metaprogramming submission never finishes compiling and holds a slot — timeout kills the process group; a 0/negative value must be refused | S | **ON** |
| AF-judge.compile_timeout_ms-2 | Only apply the timeout after compile returns | A: enforce during compile (AF-1); B: post-hoc — con: hung compiler never returns | exploit: compile-time DoS | S | **OFF** |

### `judge.output_limit_bytes` — int · operator · hot — default 1048576; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.output_limit_bytes-1 | Cap captured stdout/stderr at the limit (truncate or kill per the judge contract) and pass it into the supervisor | A: one read in the supervisor capture path, clamped — pro: stops output floods; con: must not truncate a valid answer silently — refuse with a verdict per existing contract | intended: operator tunes output cap; exploit: a program prints gigabytes to fill disk/memory — stop capturing at the cap and kill; negative must be refused | S | **ON** |
| AF-judge.output_limit_bytes-2 | Cap by checking file size after the run | A: streaming cap (AF-1); B: after-the-fact — con: the flood already filled disk | exploit: output-flood DoS | S | **OFF** |

### `judge.queue_depth_limit` — int · operator · hot — default 256; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.queue_depth_limit-1 | Refuse a new submission when the pending+queued count is at the limit, answering 429/503 with Retry-After (E9) | A: count pending rows in the submit path in the same transaction before insert — pro: backpressure; con: race under concurrent submits needs a constraint/lock; B: unbounded queue — con: one learner floods the queue | intended: operator bounds the judge backlog; exploit: a learner floods submissions to starve others — refuse beyond the limit; never count judged rows, and never let a refused submit create a row | M | **ON** |
| AF-judge.queue_depth_limit-2 | Delete old pending submissions to stay under the limit | A: refuse new (AF-1); B: evict old — con: silent data loss for other learners | exploit: flood makes a victim's queued submission disappear | M | **OFF** |

### `judge.max_attempts` — int · operator · hot — default 3; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-judge.max_attempts-1 | Bound the number of attempts a submission may be claimed for before it is marked failed/refused, refusing 0/negative | A: increment attempts on claim, compare to the setting in the worker claim/lease path — pro: stops a poison submission being retried forever; con: an infrastructure blip can consume attempts — use the declared default 3 | intended: operator tunes retry count; exploit: a submission that crashes the judge always is retried forever and wastes workers — refuse after the cap; a huge cap is a DoS, clamp | S | **ON** |
| AF-judge.max_attempts-2 | Retry forever until success | A: bounded (AF-1); B: unlimited — con: poison job loops forever | exploit: one malformed submission starves the judge | S | **OFF** |

---

## Identity

### `identity.session_idle_minutes` — int · operator · hot — default 30; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-identity.session_idle_minutes-1 | Expire a session after N minutes without activity (sliding idle window), alongside the existing absolute lifetime (E7) | A: store `last_seen_at` and check idle on every authenticated request; update on activity — pro: stolen idle sessions die; con: write on each request needs throttling; B: only absolute (current) — con: a stolen session lives the full lifetime | intended: operator shortens idle sessions for shared school machines; exploit: an unattended terminal stays signed in — idle expiry kills it; a negative/zero value must be refused (no "never expire") | M | **ON** |
| AF-identity.session_idle_minutes-2 | Make 0 mean never expire | A: positive bounded value (AF-1); B: 0 = infinite — con: an operator can silently disable expiry | exploit: forgotten shared session remains valid indefinitely | S | **OFF** |

### `identity.session_absolute_hours` — int · operator · hot — current: read by sign-in session creation; non-positive refuses sign-in

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-identity.session_absolute_hours-1 | Add a write-side range check (bound the max) and test that a non-positive value refuses rather than creating an immediately-expired session | A: validate range 1.. reasonable max at write; keep existing refusal at sign-in — pro: one visible rule; con: small; B: accept any int — con: giant lifetime effectively permanent | intended: operator sets session lifetime; exploit: an enormous value extends every session forever — clamp max; non-positive is already refused with 500 | S | **ON** |
| AF-identity.session_absolute_hours-2 | Treat 0/negative as "use default" silently | A: refuse loudly (current); B: silent default — con: hides a misconfiguration | exploit: none; con: operator thinks a different value applied | S | **OFF** |

### `identity.password_min_length` — int · operator · hot — current: read by signup password validation

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-identity.password_min_length-1 | Apply the minimum length consistently to every password-setting path (self-signup and admin create-learner/admin), refusing a weak value at write (e.g. min 8) | A: share `validate_password` across all creation paths and clamp the setting floor — pro: no weak side door; con: admin path tests; B: signup only — con: admin can create a 1-char password | intended: operator raises the school's minimum; exploit: a short password on the admin path bypasses the policy; setting a value of 1 weakens all accounts — refuse below a safe floor | S | **ON** |
| AF-identity.password_min_length-2 | Allow 0/1 | A: floor (AF-1); B: 0 accepted — con: empty passwords possible if validation becomes length >= 0 | exploit: empty/one-char admin passwords | S | **OFF** |

### `identity.lockout_threshold` / `identity.lockout_minutes` — int · operator · hot — default 10/15; current unread; F-054 deliberately uses a delay ladder and "never a lockout"

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-identity.lockout_threshold-1 | Lock the account for `lockout_minutes` after N consecutive sign-in failures | A: implement a time-boxed lockout in addition to the delay — pro: brute-force evidence; con: F-054/R4 explicitly chose delay over lockout to avoid denial of service against a learner; an attacker can lock a known student out (account DoS); B: keep the delay ladder — con: setting stays unread | intended (claimed): harder brute force; exploit: attacker learns a handle and locks the victim out for M minutes repeatedly — the misuse path is an availability attack on a specific learner; if ON, make the lock per-source or offer an admin unlock and cap; advice is OFF given the recorded decision | M | **OFF** (advice: keep the delay ladder; record the rejected lockout) |
| AF-identity.lockout_minutes-1 | Duration of the lockout when threshold is on | A: bounded minutes with an admin unlock; B: unbounded/very long — con: permanent self-lockout | intended: operator tunes lock duration; exploit: long lock on a shared account denies a class | S | **OFF** (depends on threshold decision) |
| AF-identity.lockout_threshold-2 | Count failures globally per IP rather than per account | A: per-account (AF-1); B: per-IP global — con: one school NAT is locked out for everyone | exploit: one attacker IP spoof or shared NAT denies the school | S | **OFF** |

### `identity.elevation_minutes` — int · operator · hot — default 10; current: read by `elevation_state.hpp` purpose policy

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-identity.elevation_minutes-1 | Keep the existing elevation window; add a write-side clamp (positive, bounded) and a test that an expired elevation cannot perform a secret write or irreversible action | A: validate range and keep expiry check on every action — pro: window stays bounded; con: small; B: accept any int — con: negative/zero breaks; huge value = permanent elevation | intended: operator tunes how long an elevation lasts; exploit: an elevation token reused after expiry to change a secret — expiry enforced server-side with a test; a huge window is a standing privilege — clamp | S | **ON** |
| AF-identity.elevation_minutes-2 | Allow elevation to be renewed forever while active | A: one expiry, re-request (AF-1); B: auto-renew — con: elevation never expires | exploit: stolen admin session keeps secret-write forever | S | **OFF** |

### `identity.revoke_on_password_change` — bool · operator · hot — default true; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-identity.revoke_on_password_change-1 | On a password change, revoke every other session for that account when true (keep the current one or require re-sign-in) | A: delete sessions for the account in the same transaction as the password update — pro: a stolen session dies when the owner rotates; con: needs a password-change path (none exists today) so this ships with or after that path; B: leave unread — con: a compromise survives a password change | intended: operator keeps the default on; exploit: turning it off lets an attacker with a stolen session keep access after the victim changes the password — the setting is operator-only and audited; if ON, implement the revocation where password changes happen | S | **ON** (when a password-change route exists) |
| AF-identity.revoke_on_password_change-2 | Revoke sessions on any password reset by anyone, including the current session | A: revoke others (AF-1); B: revoke all — con: the user who just changed their password is signed out too (acceptable or annoying) | intended: stronger; exploit: none; con: UX | S | **OFF** |

### `identity.argon2_memory_kib` / `identity.argon2_iterations` — int · operator · restart — current: read by `services/api/src/auth.cpp`; non-positive refuses

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-identity.argon2_memory_kib-1 | Keep the startup-read parameters; add a safe floor (OWASP recommends Argon2id with at least 19 MiB memory and 2 iterations, E5) and a maximum bound to prevent a memory DoS at sign-in | A: validate floor/ceiling at write + refuse at startup if invalid — pro: security floor and DoS ceiling; con: changes values below floor; B: accept any positive — con: 1024 KiB weakens hashing; huge KiB makes each login allocate GiB | intended: operator tunes hashing cost; exploit: an operator sets a huge memory value and every sign-in allocates it (DoS), or a tiny value weakens stored passwords; validate both bounds, never log secrets | S | **ON** |
| AF-identity.argon2_iterations-1 | Same floor/ceiling for iterations (E5) | A: validate 2..N at write and at startup — pro: one rule; con: small | intended: cost tuning; exploit: 1 iteration weakens; huge value slows all logins — clamp/refuse | S | **ON** |
| AF-identity.argon2_hot | Re-read Argon2 parameters per login without restart | A: startup-read per catalogue's `restart`; B: hot per login — con: contradicts reload class and makes old hashes verify differently | exploit: none; con: a change silently affects in-flight logins | S | **OFF** |

---

## Mail

### `mail.enabled` — bool · operator · hot — current: read by `send_mail`; disabled means no mail, signup still succeeds with `mail_sent=false`

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-mail.enabled-1 | Surface the disabled state to the admin/operator (e.g. a notice on the settings page and a clear reason in logs) and keep the refusal-by-name behaviour when misconfigured | A: read setting in the mailer (existing) + expose a status note — pro: no silent black hole; con: small; B: leave as-is — con: operator forgets mail is off and learners never verify | intended: disabling mail is explicit; exploit: with mail off, verification tokens are not delivered — an operator with mail off and registration open creates accounts that can never verify; document/refuse registration requiring email when mail is disabled? Decide as part of AF-1 | S | **ON** |
| AF-mail.enabled-2 | When mail is off, auto-verify accounts so nobody is stuck | A: keep mail-driven verification, surface the state (AF-1); B: auto-verify — con: bypasses address ownership and approval preconditions | exploit: anyone signs up with someone else's address | S | **OFF** |

### `mail.host` — text · operator · hot — current: read by `send_mail` as `smtp://host:port`

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-mail.host-1 | Validate the host shape on write (hostname/IPv4/IPv6, no scheme, no path, no whitespace/CRLF) and refuse a missing host when `mail.enabled` is true | A: closed validation at write + the existing runtime refusal naming the key — pro: prevents URL/argument injection into the curl URL; con: small; B: free text — con: `evil.test/#` or userinfo changes the SMTP target | intended: operator points at their SMTP; exploit: `@`/path/`#` injection in the hand-built `smtp://` URL redirects credentials; an SSRF target like metadata IP steals mail credentials — validate shape and consider blocking link-local/metadata hosts; refuse invalid at write | S | **ON** |
| AF-mail.host-2 | Allow a full URL with scheme/userinfo in the host field | A: host-only (AF-1); B: full URL — con: userinfo/port confusion and credential leak in logs | exploit: `smtp://user:pass@attacker` confusion | S | **OFF** |

### `mail.port` — int · operator · hot — current: read by `send_mail`; schema allows any int64

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-mail.port-1 | Validate the port is 1..65535 at write and at read, refusing 0/out-of-range by name | A: range check — pro: no malformed URL; con: small; B: any int — con: `smtp://host:70000` fails at send time | intended: operator sets the SMTP port; exploit: a negative/overflow value produces a malformed URL or connects to an unintended service — range check | S | **ON** |
| AF-mail.port-2 | Interpret 0 as "disable TLS" or another mode | A: plain range only; B: magic value — con: one field two meanings | exploit: none; con: operator surprise | S | **OFF** |

### `mail.username` — text · operator · hot — current: read by `send_mail` as SMTP user

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-mail.username-1 | Validate no CRLF/control characters (SMTP command injection through credentials is a classic), and keep it out of logs | A: reject control chars at write; mask in error messages — pro: safe; con: small; B: free text — con: SMTP protocol injection through username | intended: SMTP auth works; exploit: CRLF injection or credential leak in an error — sanitize and never print secrets in errors (existing "never print a secret's value") | S | **ON** |
| AF-mail.username-2 | Log the full SMTP URL on failure | A: redact credentials in errors/logs; B: log URL — con: credential leak to logs/metrics | exploit: anyone reading logs gets the SMTP password | S | **OFF** |

### `mail.password` — text · secret · hot — current: read by `send_mail`; secret tier, sealed, redacted in audit and page

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-mail.password-1 | Keep the sealed, write-only, redacted flow; add a test that the secret never appears in logs/errors from the mailer on failure | A: audit the mailer error path for the value and add a redaction test — pro: closes the one place a secret could leak; con: small; B: current — con: an SMTP error could include the URL with password | intended: operator sets an SMTP password; exploit: a failed connection error echoes the URL including the password to logs — assert redaction; a secret write still requires `settings:secret_write` + elevation | S | **ON** |
| AF-mail.password-2 | Store it plain text for "simplicity" | A: sealed (current, R6 check); B: plain — con: settings table/backup leak the credential | exploit: backup or DB read leaks SMTP credentials | S | **OFF** |

### `mail.from_address` — text · operator · hot — current: read by `send_mail` as the `From:` header

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-mail.from_address-1 | Validate it is a single bare address (no display name with angle-bracket injection, no CRLF), refusing control characters | A: strict address validation at write + refuse at send if invalid — pro: no header injection; con: strict parser; B: free text — con: `From: a@b\r\nBcc: victim` injects headers | intended: operator sets the sender; exploit: SMTP header injection to send mail to hidden recipients or spoof a body — reject CRLF and angle-bracket/header syntax; require a display name only through a sanitized field | S | **ON** |
| AF-mail.from_address-2 | Allow display name and raw header text | A: bare validated address (AF-1); B: raw header — con: header injection | exploit: Bcc/add-header injection | S | **OFF** |

### `mail.starttls` — bool · operator · hot — default true; current: read by `send_mail` (CURLUSESSL_ALL vs NONE)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-mail.starttls-1 | Refuse or warn when `mail.starttls` is false with credentials configured, and never send credentials in plaintext | A: keep the switch but make plaintext an explicit, audited, owner-only mode (or refuse when username/password set and host is not loopback) — pro: accidental plaintext auth prevented; con: some local relays need it; B: honour false freely — con: SMTP credentials on the wire | intended: local relay without TLS still works; exploit: a network observer reads the SMTP password on port 587 — refuse credentials over plaintext unless a documented local relay exception | S | **ON** |
| AF-mail.starttls-2 | Always use STARTTLS regardless of the setting | A: explicit setting with guard (AF-1); B: ignore the setting — con: unread field | intended: none; con: a control that does nothing | S | **OFF** |

---

## HTTP

### `http.request_timeout_seconds` — int · operator · hot — default 15; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-http.request_timeout_seconds-1 | Apply the request timeout at the api server/handler boundary (Drogon client + server timeouts), clamped to a positive range | A: read setting at startup or per request and configure Drogon's timeout — pro: slowloris bound; con: reload class hot but Drogon timeout is global, so apply at startup or per-request deadline; B: fixed — con: unread | intended: operator tunes the timeout; exploit: a slow client holds a connection/worker forever with an enormous value — clamp max; 0/negative must be refused | S | **ON** |
| AF-http.request_timeout_seconds-2 | Let 0 mean unlimited | A: bounded positive (AF-1); B: 0 = no timeout — con: connection exhaustion | exploit: slowloris | S | **OFF** |

### `http.max_body_bytes` — int · operator · hot — default 1048576; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-http.max_body_bytes-1 | Enforce a maximum request body size at the api pre-routing advice, returning 413 (E9) before handlers buffer or parse | A: one bound shared with `content.max_upload_bytes` where the smaller applies — pro: stops body-based memory DoS; con: must not break legitimate uploads (order the two keys clearly); B: proxy only — con: internal callers bypass Caddy | intended: operator sets the request cap; exploit: send a 10 GiB body to a public POST — reject by Content-Length and streaming count before parsing; negative/0 must be refused | S | **ON** |
| AF-http.max_body_bytes-2 | Check the size only in the form parser after buffering | A: early reject (AF-1); B: after parse — con: body already in memory | exploit: memory exhaustion | S | **OFF** |

### `http.trust_proxy_hops` — int · operator · hot — default 1; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-http.trust_proxy_hops-1 | Configure how many proxy hops' `X-Forwarded-For` entries the api trusts when deriving the client IP; 0 ignores the header, >0 trusts exactly N right-most hops | A: explicit hop count implemented by stripping untrusted left entries (E14) — pro: correct client IP for rate limits/audit behind Caddy; con: misconfiguration is a security bug; B: trust the whole header — con: client spoofs its IP | intended: Caddy sits in front so the real client IP is known; exploit: with a too-high hop count or trusting the left-most entry, a client sends a forged XFF and bypasses per-IP limits or hides in audit — trust only the configured number of right-most hops, and never trust the header when 0; clamp to a small max | M | **ON** |
| AF-http.trust_proxy_hops-2 | Trust the left-most X-Forwarded-For value | A: right-most hop count (AF-1); B: left-most — con: trivially spoofed | exploit: per-IP rate limit and audit IP forgery | S | **OFF** |

### `http.hsts_max_age` — int · operator · hot — default 31536000; current unread; Caddy sets HSTS in deploy/Caddyfile (R5)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-http.hsts_max_age-1 | Set the HSTS max-age header from the setting on TLS responses (or keep it in the proxy and refuse the duplicate) — choose one owner | A: api emits `Strict-Transport-Security: max-age=N` when N > 0 and TLS mode is not off, proxy stops setting it (single owner); validate non-negative bounded max-age (E3/E8); B: two owners — con: duplicate/conflicting headers and a gate that refuses report-only-like drift (R5) | intended: operator tunes HSTS; exploit: 0 disables HSTS and exposes downgrade; an absurd value makes a mistake permanent for a year — allow 0 but document/audit it; only emit over TLS; refuse negative | S | **ON** (advice: single owner, api or proxy, decided in the step) |
| AF-http.hsts_max_age-2 | Allow the api and Caddy to both emit HSTS with different values | A: one owner (AF-1); B: both — con: browser sees one header; the gate/config drifts | exploit: confusing policy; downgrade if one is 0 | S | **OFF** |

### `http.csp_report_only` — bool · operator · hot — default false; current unread; R4 F-078 and R5/check-deploy refuse a report-only policy

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-http.csp_report_only-1 | When true, emit the CSP header as `Content-Security-Policy-Report-Only` instead of enforcing | A: keep enforcing (current, R5) — pro: XSS stays blocked; B: report-only toggle — con: the deployment gate explicitly refuses a report-only policy because it stops blocking; it weakens F-078; a compromised/mistaken operator turns off XSS protection site-wide | intended (claimed): test a policy without breaking pages; exploit: with report-only, any injection runs and is merely reported — the operator has disabled the control; evidence E2 says Report-Only never blocks; advice OFF — use it only in a staging deploy, not this switch | S | **OFF** |
| AF-http.csp_report_only-2 | Report-only as the default | A: enforcing (current); B: report-only default — con: insecure default | exploit: XSS everywhere until someone reads reports | S | **OFF** |

### `http.cors_origins` — text · operator · hot — default empty; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-http.cors_origins-1 | Add `Access-Control-Allow-Origin` for an explicit list of origins (exact match, no wildcard with credentials, no `null`), on read-only public endpoints only | A: strict allowlist with exact scheme+host+port, `Vary: Origin`, never reflect unknown origins, no credentials by default (E4); pro: a separate front-end origin can call the api; con: cookie sessions across origins need `SameSite=None; Secure` and CSRF rework — high risk; B: no CORS (current same-origin app) — pro: no cross-origin surface | intended: a separate origin can read public data; exploit: a reflective CORS misconfig (`ACAO: <request Origin>` + `ACAC: true`) lets any site read signed-in responses — exact allowlist, never wildcard with credentials, never reflect, test with an evil origin; advice OFF for this same-origin app | M | **OFF** (advice: keep the app same-origin; if ON, read-only + exact list + evil-origin test) |
| AF-http.cors_origins-2 | Reflect the request Origin when the list is non-empty | A: exact list (AF-1); B: reflect — con: classic CORS bypass | exploit: any website reads authenticated api responses | S | **OFF** |

### `http.workers` — int · operator · restart — default 4; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-http.workers-1 | Set the HTTP server worker/thread count at process start (restart class), clamped 1..N | A: startup read passed to Drogon `setThreadNum` — pro: matches the release's CPU; con: wrong value under/over-subscribes; B: fixed 4 — con: unread | intended: operator sizes the server for the host; exploit: 0 crashes or hangs the server, huge value exhausts threads/memory — clamp/refuse; restart-only so no mid-flight change | S | **ON** |
| AF-http.workers-2 | Resize workers hot | A: startup only; B: hot — con: contradicts restart class and cannot resize Drogon threads safely | exploit: race/resource exhaustion | M | **OFF** |

---

## Observability and audit

### `observability.log_level` — text · operator · hot — default info; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-observability.log_level-1 | Set the log threshold from a closed set (`debug`, `info`, `warn`, `error`); refuse unknown values, default `info` | A: closed enum + logger level — pro: troubleshooting without rebuild; con: debug can expose request bodies/secrets — ensure the redaction rules hold at debug and add a test (E12); B: free text — con: invalid level silently disables or floods logs | intended: operator raises/lowers verbosity; exploit: debug logs a secret value/token into log files — test that secrets stay redacted at every level, and cap the level; advice ON with redaction proof | S | **ON** |
| AF-observability.log_level-2 | Allow `trace` logging of full requests including bodies | A: enum without body logging (AF-1); B: full request trace — con: passwords, secrets, submissions in logs | exploit: credential/PII leak through logs (R8/ADR 0064) | S | **OFF** |

### `observability.metrics_enabled` — bool · operator · hot — default true; current unread; `/metrics` always served

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-observability.metrics_enabled-1 | When false, answer the metrics path with 404; when true, serve as today (keeping the path configurable) | A: read setting in the metrics route — pro: operators can close the scrape surface; con: an existing Prometheus job breaks (operator's choice); B: always serve — con: unread | intended: close metrics on a public deployment; exploit: metrics endpoints leak queue depth/version/error rates to anyone who can reach the api — if the api is exposed, 404 when disabled; note the proxy should also restrict it | S | **ON** |
| AF-observability.metrics_enabled-2 | Also require an auth token for /metrics | A: switch off/on only; B: bearer token — con: new secret/header contract | intended: protect metrics while enabled; exploit: public metrics exposure | M | **OFF** (advice: restrict at proxy instead) |

### `observability.metrics_path` — text · operator · restart — default `/metrics`; current unread; `/metrics` route fixed

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-observability.metrics_path-1 | Register the metrics handler at the configured path at startup (restart), validating one rooted safe path segment (no `..`, no whitespace, no collision with healthz/settings/auth) | A: startup read + validate — pro: obscurity against scanners; con: not security by itself, and the old path must 404; B: fixed route — con: unread | intended: operator moves the scrape endpoint; exploit: a path like `/../settings` or a collision overrides an existing route — validate shape and reject reserved routes; do not treat the path as auth | S | **ON** |
| AF-observability.metrics_path-2 | Hot-move the route | A: startup only (AF-1); B: hot — con: Drogon cannot unregister a route cleanly | exploit: two metrics routes; route collision | S | **OFF** |

### `observability.trace_sample_per_mille` — int · operator · hot — default 0; current unread; no tracing implementation exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-observability.trace_sample_per_mille-1 | Sample 0..1000 per mille of requests when a tracing exporter exists | A: defer until a tracing implementation exists — con: setting would be a promise; B: build tracing now — con: new subsystem | intended (future): sample traces; exploit: 1000 means every request traced, memory/latency; validate range | L | **OFF** (defer) |
| AF-observability.trace_sample_per_mille-2 | Accept any integer and treat >1000 as 100% | A: clamp 0..1000 and refuse out of range; B: accept — con: overflow/negative confusion | exploit: negative sample breaks counters; huge value traces everything | S | **OFF** |

### `observability.alert_queue_depth` / `observability.alert_latency_p95_ms` — int · operator · hot — default 64/500; current unread; no alerting subsystem exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-observability.alert_queue_depth-1 | Expose a boolean/gauge `alert_queue_depth` when the judge queue depth exceeds the threshold, and/or log a warning | A: derive a metric in /metrics (no external alerting) — pro: small, testable; con: needs a consumer; B: push alerts — con: new integration | intended: operator sets the threshold; exploit: none (read-only metric) — but avoid printing queue details to public pages | S | **OFF** (defer until an alert consumer is decided) |
| AF-observability.alert_latency_p95_ms-1 | Same for p95 submission latency | A: gauge when p95 exceeds — pro: testable; B: external alert — con: integration | intended: operator tunes the SLO signal; exploit: none | S | **OFF** (defer until a consumer exists) |
| AF-observability.alert_threshold-2 | Use the two values to block submissions above the threshold | A: metric only; B: blocking — con: a latency spike refuses learners | exploit: a slow judge denies service | S | **OFF** |

### `audit.retention_days` — int · operator · hot — default 365; current unread; audit rows are append-only evidence

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-audit.retention_days-1 | Delete audit rows older than N days with a scheduler/job | A: keep audit rows (default append-only) — pro: evidence and ADR 0064 account history; con: table grows; B: prune older than N — con: destroys the audit trail, including who approved/changed what; a compromised session could shorten retention and erase its tracks — if ON, floor (e.g. 90 days), audit the prune itself, and never allow below the floor | intended (claimed): storage bound; exploit: admin sets 1 day and the evidence of an action disappears — retention is itself an evidence control; advice OFF | M | **OFF** |
| AF-audit.retention_days-2 | Prune per request or on login | A: no prune; B: request-time prune — con: unpredictable and can delete during an investigation | exploit: trigger a write and erase history | S | **OFF** |

### `audit.record_client_ip` — bool · operator · hot — default false; current unread; ADR 0064 minimises PII for minors

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-audit.record_client_ip-1 | When true, record the client IP on audit rows (derived per `http.trust_proxy_hops`); default false | A: keep default false, and when on document retention/erasure of the IP under ADR 0064 (it is personal data of minors) — pro: forensic capability for a school; con: privacy impact; B: always record — con: contradicts default/privacy; C: never record — con: less forensics | intended: operator opts into IP evidence; exploit: IP is PII of minors and can be leaked by an admin read or backup — record only with an explicit operator decision, redact in backups like email, bound retention; advice OFF by default (keep false) | S | **OFF** (advice: opt-in only, never a default; do not implement until retention/redaction for IP is decided) |
| AF-audit.record_client_ip-2 | Record IP unconditionally | A: default false; B: always — con: privacy/PII and minors | exploit: PII disclosure; no consent | S | **OFF** |

---

## Backup

### `backup.enabled` — bool · operator · hot — default true; current unread; backup is a deploy job (deploy/backup/run.sh)

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-backup.enabled-1 | Have the backup run read the switch and skip when false, logging an explicit "disabled" line; refuse to treat a disabled backup as success in any health check | A: read in the backup job (deployment script would need DB access; the deploy job already has it) — pro: operator can pause backups; con: a setting that can silently stop backups is a data-loss switch; if ON, an explicit audited warning and a metrics signal "backups disabled" is required; B: keep backup controlled by deployment config — con: unread | intended: pause during maintenance; exploit: a compromised admin session disables backups before a destructive act (no backup to restore) — treat as high risk; advice OFF (deployment-owned) | M | **OFF** (advice: leave backup scheduling to the deployment, not an operator panel switch) |
| AF-backup.enabled-2 | Auto-enable when backup.enabled is false but a schedule exists | A: no; B: auto — con: operator intent ignored | exploit: none; con: confusion | S | **OFF** |

### `backup.schedule` — text · operator · hot — default `0 3 * * *`; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-backup.schedule-1 | Drive the backup job's cron schedule from the setting | A: keep cron in the deployment's timer/config (it has the credentials and clock) — pro: one scheduler, no DB dependency for the job; con: unread; B: read in a container scheduler — con: new scheduler code, invalid cron can disable backups silently | intended: operator changes the backup hour; exploit: an invalid or empty schedule silently stops backups (same data-loss path as `backup.enabled`); if ON, validate the 5-field cron and fail loudly | M | **OFF** (advice: deployment-owned) |
| AF-backup.schedule-2 | Accept an arbitrary string and let cron fail at runtime | A: validate; B: free text — con: silent failure | exploit: backup stops | S | **OFF** |

### `backup.retention_daily` / `backup.retention_weekly` / `backup.retention_monthly` — int · operator · hot — default 7/4/3; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-backup.retention_daily-1 | Prune daily archives older than N (and likewise weekly/monthly) in the backup job | A: keep retention in the backup script/config; B: read the setting — con: deleting archives from a panel switch risks permanent loss with no restore drill; if ON, require a positive floor (e.g. >= 2), audit the prune, and never prune the last verified backup | intended: operator tunes archive count; exploit: set 0 and the only backup is deleted before the next run — floor and proof the last good archive survives | M | **OFF** (advice: deployment-owned; if ON, floor + test) |
| AF-backup.retention_weekly-1 / monthly-1 | Same for weekly and monthly counts | A: deployment-owned; B: setting with floors | intended: tuned retention; exploit: zeroing all tiers deletes all history | M | **OFF** |

### `backup.age_recipient` — text · operator · hot — default empty; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-backup.age_recipient-1 | Read the age public key from settings for backup encryption | A: keep the recipient in deployment config (backup/run.sh already refuses without a public key); B: read from settings — con: a secret-write compromise can swap the recipient to an attacker's key so backups are encrypted to them and unreadable on restore; validate an `age1...` public key shape (E11) and audit; advice OFF (deployment-owned) | intended: operator sets the public key; exploit: swap recipient silently, then a restore is impossible and future backups leak — keep in deployment config or require two-person elevation | M | **OFF** |
| AF-backup.age_recipient-2 | Accept a private key in this public-tier-looking field | A: public key only; B: private key — con: secret in an operator-readable setting | exploit: key disclosure | S | **OFF** |

### `backup.offsite_url` — text · operator · hot — default empty; current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-backup.offsite_url-1 | Read the offsite destination URL from settings for backup upload | A: keep in deployment config beside credentials — pro: one credential set; con: unread; B: read from settings — con: redirecting backups to an attacker's bucket exfiltrates the entire database and task bytes; validate https and reconcile with the credential pair | intended: operator sets where archives go; exploit: admin changes URL and the next backup uploads the encrypted (or unencrypted if misconfigured) archive to an attacker — keep deployment-owned; if ON, require the credentials in the same transaction and refuse non-https | M | **OFF** (advice: deployment-owned; docs note this surface is not in this tree) |
| AF-backup.offsite_url-2 | Allow http:// or a URL with embedded credentials | A: https only, credentials separate; B: allow — con: plaintext archive/keys over the wire | exploit: sniff or leak credentials in URLs/logs | S | **OFF** |

### `backup.offsite_access_key_id` / `backup.offsite_secret_access_key` — text · secret · hot — catalogued, undeclared on purpose (R1: no default for a credential); current unread

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-backup.offsite_access_key_id-1 | Add readers for the offsite credentials so the backup job can use them | A: keep them in the deployment's credential file (root-owned, as R1 says deployment identity/credentials are not settings) — pro: a compromised admin panel cannot exfiltrate/redirect backups; con: the two catalogue keys stay unread; B: read from sealed settings — con: the setting service becomes the credential store; still needs a default-free declaration and a backup-surface implementation; if ON, sealed + never returned + audited | intended: operator configures offsite storage; exploit: credential readable/writable through the panel if any read-back leaks; changing the pair redirects backup data — advice OFF | M | **OFF** |
| AF-backup.offsite_secret_access_key-1 | Same for the secret key | A: deployment file only; B: sealed settings — con: same as above | exploit: backup credential theft -> download or overwrite offsite backups | M | **OFF** |

---

## Feature switches

General rule (R1): a feature switch hides an entry point and refuses its routes; it never deletes data and never skips an authorization check. A switch no route reads is a promise nobody keeps. All surfaces not built today must stay **OFF** (no placeholder).

### `features.contests` — bool · operator · hot — default true; current unread; no contest surface exists in cms-learn

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-features.contests-1 | When false, hide a contest nav entry and refuse contest routes when they exist | A: defer until a contest surface exists — con: wiring now changes nothing; B: add a placeholder "contests" page — con: violates no-placeholder invariant | intended (future): disable contests per site (this repo is not the contest system; R1 "What this repo is"); exploit: a disabled feature still reachable by direct URL if only hidden — the route must refuse with 404 and keep auth intact | S | **OFF** (defer) |
| AF-features.contests-2 | Turn the default off since the surface does not exist | A: leave default true — con: a switch with no surface; B: default off — con: catalogue default change requires ADR; advice: leave the catalogue default unchanged and do not wire until the surface exists | intended: none today; exploit: none | S | **OFF** |

### `features.practice` — bool · operator · hot — default true; current: read by `/tasks` route (404 when off), not offered on the settings page (not in `implemented_settings`), nav link still shown

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-features.practice-1 | Complete the switch: hide the task-list entry points (header `All tasks`, home stage links) when off, keep the route's 404 refusal, and add `features.practice` to the offered settings list (R3/ADR 0054 §6) | A: one helper in `shell_model`/page model to filter nav and links + add the key to `implemented_settings()` + update the route/unit tests — pro: the switch finally hides the door as well as refusing the route; con: template/model changes; B: only the route refusal (current) — con: learners click a link to a 404 | intended: turning practice off removes the practice surface everywhere; exploit: direct URL still answers 404 (existing), and a hidden link must not become the only check — verify the route still refuses; the 404 body must not leak task data | S | **ON** |
| AF-features.practice-2 | Also refuse `/tasks/{id}` and `/progress` when practice is off | A: only the list route (current) and hide links; B: refuse all task routes — con: progress is a different feature; hiding the practice list should not break a learner's progress view; decide explicitly | intended: broader off; exploit: none; con: scope creep | S | **OFF** |

### `features.forum` — bool · operator · hot — default false; current unread; no forum surface exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-features.forum-1 | Wire the switch to a forum route when one ships; default false | A: defer until the forum surface exists — con: wiring now is a no-op; B: build a placeholder forum — con: placeholder and a new moderation surface | intended (future): forum off by default; exploit: turning it off must not remove authorization from forum data — the switch is not an auth check (R1) | M | **OFF** (defer) |
| AF-features.forum-2 | Enable the switch now by default off (no surface) | A: unchanged default; B: no code — con: a switch no route reads (R1 says a surface that ships must read it) | intended: none; exploit: none | S | **OFF** |

### `features.certificates` — bool · operator · hot — default false; current unread; no certificate surface exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-features.certificates-1 | Wire the switch when certificates exist; keep default false | A: defer — con: no surface; B: build placeholder — con: placeholder | intended (future): opt-in certificates; exploit: a certificate route must still check completion/ownership, not just the switch | M | **OFF** (defer) |
| AF-features.certificates-2 | Turn certificates on by default | A: default false; B: true — con: a feature nobody built promised by default | intended: none; exploit: none | S | **OFF** |

### `features.search` — bool · operator · hot — default true; current unread; no search route exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-features.search-1 | Wire search switch when search ships; hide entry point + refuse route | A: defer — con: no search surface; B: build search now — con: new surface and indexing scope | intended (future): disable search; exploit: search must filter by visibility/audience (a hidden task can leak through search results) — test that the switch off 404s and search on still hides invisible tasks | M | **OFF** (defer) |
| AF-features.search-2 | Build a simple task search now behind the switch | A: defer; B: build — con: scope | exploit: visibility leak via search index | L | **OFF** |

### `features.profile_editing` — bool · operator · hot — default true; current unread; no profile-edit surface exists

| ID | Candidate | Options, pros/cons, evidence | Intended / exploit-misuse path | Cost | Advice |
|---|---|---|---|---|---|
| AF-features.profile_editing-1 | Wire the switch when profile editing ships; hide the control and refuse the route | A: defer — con: no surface; B: build a profile edit form now — con: new surface + PII decisions | intended (future): schools disable self-edit; exploit: editing must not change handle to another learner's/reserved `closed-` tombstone or change role — authorization unchanged by the switch | M | **OFF** (defer) |
| AF-features.profile_editing-2 | Add a placeholder profile form | A: defer; B: placeholder — con: violates no-placeholder | intended: none; exploit: arbitrary profile writes | S | **OFF** |

---

## Decision ledger

Accepted decisions are appended here and in `docs/decisions/0072-adaptive-features.md`. Pending until the operator answers the decision card.

| Candidate | Decision | Date | Record |
|---|---|---|---|
| AF-site.name-1 | accepted: enable | 2026-12-18 | docs/decisions/0072-adaptive-features.md |
| AF-site.name-2 | accepted: enable | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.name-3 | decided: disable raw HTML; keep escaped text (sanitized and raw options rejected) | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.tagline-1 | accepted: enable | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.tagline-2 | decided: disable raw HTML; keep escaped text | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.base_url-1 | accepted: enable | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.base_url-2 | decided: no setting-derived redirects; fixed relative paths | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.contact_email-1 | accepted: enable | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.contact_email-2 | decided: disable raw HTML; keep escaped text link | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.locale_default-1 | accepted: enable | 2026-12-19 | docs/decisions/0072-adaptive-features.md |
| AF-site.locale_default-2 | accepted: declared site.locales + English base; Thai is one dictionary | 2026-12-20 | docs/decisions/0072-adaptive-features.md |
| AF-site.locales-1 | accepted: enable the declared locale list for policy A | 2026-12-20 | docs/decisions/0072-adaptive-features.md |
| AF-site.locales-2 | accepted: any declared tag allowed with English base copy | 2026-12-20 | docs/decisions/0072-adaptive-features.md |
| AF-site.timezone-1 | accepted: enable | 2026-12-20 | docs/decisions/0072-adaptive-features.md |
| AF-site.timezone-2 | decided: startup only; no hot timezone change | 2026-12-20 | docs/decisions/0072-adaptive-features.md |
| AF-site.maintenance_mode-1 | accepted: 503 maintenance page | 2026-12-20 | docs/decisions/0072-adaptive-features.md |
| AF-site.maintenance_message-1 | accepted: escaped message on the maintenance page | 2026-12-20 | docs/decisions/0072-adaptive-features.md |
| AF-site.maintenance_mode-2 | decided: keep 503 for reads and writes | 2026-12-20 | docs/decisions/0072-adaptive-features.md |
