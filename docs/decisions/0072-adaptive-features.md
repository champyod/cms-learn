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
