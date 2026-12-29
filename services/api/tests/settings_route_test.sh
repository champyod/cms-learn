#!/usr/bin/env bash
# Posts a settings form through the real route and checks what it wrote, and what it refused.
#
# The settings page renders one field per *offered* key — the ones a service actually reads (ADR 0054 §5) — and each
# field states its scope, who may change it, what a change costs and whether it is stored sealed. The route is exercised
# the way a browser posts it: cookie in, form body in, row out. It skips (exit 77) when the PostgreSQL server
# binaries are not installed.
set -uo pipefail

binary="${1:?usage: settings_route_test.sh <path to cms_api>}"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"

# shellcheck source=../../../tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

pg_cluster_binaries
for tool in initdb pg_ctl psql curl; do
  command -v "$tool" >/dev/null 2>&1 || { echo "  skipped: $tool is not installed"; exit 77; }
done

work="$(mktemp -d)"
port=$((57600 + (RANDOM % 400)))
listen_port=$((19600 + (RANDOM % 400)))
panel_port=$((listen_port + 500))
database=cmslearn_settings_route_probe
writer="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee11"
writer_session="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee12"
reader="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee13"
reader_session="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee14"
role="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee15"

cleanup() {
  [ -n "${api_pid:-}" ] && kill "$api_pid" 2>/dev/null
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

pass=0
fail=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }

psql_db() { psql -X -h "$work" -p "$port" -U postgres -d "$database" -tAq -v ON_ERROR_STOP=1 "$@"; }

pg_cluster_prepare "$work" || { echo "  [!!] the cluster cannot be handed to the postgres user"; exit 1; }
pg_cluster_init "$work" >"$work/initdb.log" 2>&1 || { echo "  [!!] initdb failed"; exit 1; }
pg_cluster_start "$work" "$port" "$work/pg.log" >/dev/null 2>&1 || { echo "  [!!] pg_ctl failed"; exit 1; }

# The scratch cluster is built the way the deployment builds one: the plan's owner role exists before
# apply-plan runs, so a role the schema references is never missing.
pg_cluster_create_owner "$repo" "$work" "$port" \
  || { echo "  [!!] the deployment owner role cannot be created"; exit 1; }
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$repo/deploy/postgres/roles.sql" >/dev/null 2>&1
psql -X -h "$work" -p "$port" -U postgres -q -c "CREATE DATABASE $database" >/dev/null 2>&1
PGHOST="$work" PGPORT="$port" PGDATABASE="$database" PGUSER=postgres \
  bash "$repo/tools/apply-plan.sh" >"$work/apply.log" 2>&1 \
  || { echo "  [!!] apply-plan failed"; tail -5 "$work/apply.log"; exit 1; }

# Two live administrator sessions: one whose role holds settings:write, and one that holds no role at all.
# Both are administrators, because a capability is reached through an administrator's roles and a learner
# holds none.
psql_db <<SQL >/dev/null || { echo "  [!!] fixture insert failed"; exit 1; }
INSERT INTO admin_accounts (id, handle, status)
  VALUES ('$writer', 'settings-writer', 'active'), ('$reader', 'settings-reader', 'active');
INSERT INTO roles (id, name) VALUES ('$role', 'settings_operator');
INSERT INTO role_capabilities (role_id, capability)
  VALUES ('$role', 'settings:write'), ('$role', 'settings:secret_write'), ('$role', 'settings:read');
INSERT INTO admin_roles (admin_id, role_id) VALUES ('$writer', '$role');
INSERT INTO sessions (id, account_kind, admin_id, expires_at)
  VALUES ('$writer_session', 'admin', '$writer', now() + interval '1 hour');
INSERT INTO sessions (id, account_kind, admin_id, expires_at)
  VALUES ('$reader_session', 'admin', '$reader', now() + interval '1 hour');
SQL

cat >"$work/host.env" <<ENV
CMSLEARN_LISTEN_ADDRESS=127.0.0.1
CMSLEARN_LISTEN_PORT=$listen_port
CMSLEARN_PANEL_LISTEN_ADDRESS=127.0.0.1
CMSLEARN_PANEL_LISTEN_PORT=$panel_port
CMSLEARN_DATABASE_URL=host=$work port=$port dbname=$database user=postgres
CMSLEARN_SEAL_KEY=0123456789abcdef0123456789abcdef
CMSLEARN_BOOTSTRAP_ADMIN=operator@example.org
CMSLEARN_TLS_MODE=proxy
CMSLEARN_ADMIN_SOCKET=$work/admin.sock
CMSLEARN_ADMIN_UID=$(id -u)
CMSLEARN_TEMPLATE_ROOT=$repo/services/api/templates
CMSLEARN_STATIC_ROOT=$repo/web/public
ENV

CMSLEARN_HOST_FILE="$work/host.env" "$binary" >"$work/api.log" 2>&1 &
api_pid=$!
sleep 2

if ! kill -0 "$api_pid" 2>/dev/null; then
  bad "the api started" "$(tail -3 "$work/api.log")"
  printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
  exit 1
fi
ok "the api started"

reply="$(curl -s --max-time 20 -D "$work/headers" -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "mail.password=hunter2" \
  --data-urlencode "site.name=CMS Learn Probe" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"

[ "$status" = "303" ] && ok "a catalogued form from a live session is accepted" \
  || bad "a catalogued form from a live session is accepted" "HTTP $status: $body"

if grep -qi '^location: /settings' "$work/headers"; then
  ok "the redirect names the settings page"
else
  bad "the redirect names the settings page" "$(grep -i '^location:' "$work/headers" || echo 'no Location')"
fi

case "$body" in
  *hunter2*) bad "the response carries no secret value" "the body repeats hunter2" ;;
  *) ok "the response carries no secret value" ;;
esac

if printf '%s' "$body" | grep -Eq 'password[^[:alnum:]]*hunter2'; then
  bad "the response does not echo the password field" "the body repeats password=hunter2"
else
  ok "the response does not echo the password field"
fi

# The row holds the seal, never the secret: the api seals a catalogued secret before the write, and the schema refuses a
# secret-kind row that does not start with the sealed prefix, so this is the proof of both.
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'mail.password'")"
case "$stored" in
  sealed:v1:*) ok "the secret reached the settings row sealed" ;;
  *) bad "the secret reached the settings row sealed" "stored: ${stored:-nothing}" ;;
esac
case "$stored" in
  *hunter2*) bad "the row carries no part of the secret" "the row repeats hunter2" ;;
  *) ok "the row carries no part of the secret" ;;
esac

# The stored site name reaches every page's title and header, not only the settings form.
signin_page="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_page" in
  *'<title>CMS Learn Probe</title>'*) ok "every page renders the stored site name in its title" ;;
  *) bad "every page renders the stored site name in its title" "the sign-in page does not carry the written name" ;;
esac

# Markup in the stored name is text, never script: the write accepts it and the page escapes it.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.name=<script>alert(1)</script>" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a site name carrying markup is stored as text" \
  || bad "a site name carrying markup is stored as text" "HTTP $status: $body"
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.name'")"
[ "$stored" = "<script>alert(1)</script>" ] && ok "the stored name keeps the markup as bytes" \
  || bad "the stored name keeps the markup as bytes" "stored: ${stored:-nothing}"
signin_markup="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_markup" in
  *'&lt;script&gt;alert(1)&lt;/script&gt;'*) ok "every page escapes stored markup as text" ;;
  *) bad "every page escapes stored markup as text" "the sign-in page does not carry the escaped name" ;;
esac
case "$signin_markup" in
  *'<script>alert(1)</script>'*) bad "a stored markup name never runs as script" "the page carries a raw script tag" ;;
  *) ok "a stored markup name never runs as script" ;;
esac

# Control characters are refused at the write, and the row keeps the value it already held.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.name=Line"$'\n'"Break" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "a site name carrying a control character is refused" \
  || bad "a site name carrying a control character is refused" "HTTP $status: $body"
case "$body" in
  *site.name*) ok "the refusal names the site name field" ;;
  *) bad "the refusal names the site name field" "got: ${body:-nothing}" ;;
esac
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.name'")"
[ "$stored" = "<script>alert(1)</script>" ] && ok "the refused site name leaves the row unchanged" \
  || bad "the refused site name leaves the row unchanged" "stored: ${stored:-nothing}"

# The stored site tagline renders under the brand on every page, and an empty tagline renders no element.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.tagline=Learn competitive programming" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a site tagline is accepted from a live session" \
  || bad "a site tagline is accepted from a live session" "HTTP $status: $body"
signin_tagline="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_tagline" in
  *'Learn competitive programming'*) ok "every page renders the stored tagline in the header" ;;
  *) bad "every page renders the stored tagline in the header" "the sign-in page does not carry the written tagline" ;;
esac

# Markup in the stored tagline is text, never script: the write accepts it and the page escapes it.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.tagline=<script>tag(1)</script>" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a tagline carrying markup is stored as text" \
  || bad "a tagline carrying markup is stored as text" "HTTP $status: $body"
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.tagline'")"
[ "$stored" = "<script>tag(1)</script>" ] && ok "the stored tagline keeps the markup as bytes" \
  || bad "the stored tagline keeps the markup as bytes" "stored: ${stored:-nothing}"
signin_tagline_markup="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_tagline_markup" in
  *'&lt;script&gt;tag(1)&lt;/script&gt;'*) ok "every page escapes stored tagline markup as text" ;;
  *) bad "every page escapes stored tagline markup as text" "the sign-in page does not carry the escaped tagline" ;;
esac
case "$signin_tagline_markup" in
  *'<script>tag(1)</script>'*) bad "a stored markup tagline never runs as script" "the page carries a raw script tag" ;;
  *) ok "a stored markup tagline never runs as script" ;;
esac

# Control characters are refused at the write, and the row keeps the value it already held.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.tagline=Line"$'\n'"Break" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "a tagline carrying a control character is refused" \
  || bad "a tagline carrying a control character is refused" "HTTP $status: $body"
case "$body" in
  *site.tagline*) ok "the refusal names the tagline field" ;;
  *) bad "the refusal names the tagline field" "got: ${body:-nothing}" ;;
esac
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.tagline'")"
[ "$stored" = "<script>tag(1)</script>" ] && ok "the refused tagline leaves the row unchanged" \
  || bad "the refused tagline leaves the row unchanged" "stored: ${stored:-nothing}"

# An empty tagline clears the row and the header no longer carries a tagline element.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.tagline=" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "an empty tagline is accepted" \
  || bad "an empty tagline is accepted" "HTTP $status: $body"
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.tagline'")"
[ -z "$stored" ] && ok "an empty tagline empties the row" \
  || bad "an empty tagline empties the row" "stored: ${stored:-nothing}"
signin_cleared="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_cleared" in
  *'tag(1)'*) bad "an empty tagline removes the tagline element" "the page still carries the old tagline" ;;
  *) ok "an empty tagline removes the tagline element" ;;
esac

# A bare http(s) base origin supplies the canonical link on the page; an invalid origin is refused.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.base_url=https://school.example" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a bare https origin is accepted as the base URL" \
  || bad "a bare https origin is accepted as the base URL" "HTTP $status: $body"
signin_base="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_base" in
  *'rel="canonical" href="https://school.example/signin"'*) ok "the page carries the canonical link from the base URL" ;;
  *) bad "the page carries the canonical link from the base URL" "the sign-in page has no matching canonical link" ;;
esac

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.base_url=https://school.example/path" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "a base URL carrying a path is refused" \
  || bad "a base URL carrying a path is refused" "HTTP $status: $body"
case "$body" in
  *site.base_url*) ok "the refusal names the base URL field" ;;
  *) bad "the refusal names the base URL field" "got: ${body:-nothing}" ;;
esac
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.base_url'")"
[ "$stored" = "https://school.example" ] && ok "the refused base URL leaves the row unchanged" \
  || bad "the refused base URL leaves the row unchanged" "stored: ${stored:-nothing}"

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.base_url=" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "an empty base URL is accepted" \
  || bad "an empty base URL is accepted" "HTTP $status: $body"
signin_no_base="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_no_base" in
  *'rel="canonical"'*) bad "an empty base URL removes the canonical link" "the page still carries a canonical link" ;;
  *) ok "an empty base URL removes the canonical link" ;;
esac
# A stored contact address renders as an escaped mailto link; an invalid address is refused.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.contact_email=school@example.org" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a bare email address is accepted as the contact" \
  || bad "a bare email address is accepted as the contact" "HTTP $status: $body"
signin_contact="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_contact" in
  *'href="mailto:school@example.org"'*) ok "the footer carries the contact mailto link" ;;
  *) bad "the footer carries the contact mailto link" "the sign-in footer has no mailto link" ;;
esac

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.contact_email=school@example.org?bcc=evil@example.org" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "a contact address carrying mailto parameters is refused" \
  || bad "a contact address carrying mailto parameters is refused" "HTTP $status: $body"
case "$body" in
  *site.contact_email*) ok "the refusal names the contact email field" ;;
  *) bad "the refusal names the contact email field" "got: ${body:-nothing}" ;;
esac
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.contact_email'")"
[ "$stored" = "school@example.org" ] && ok "the refused contact leaves the row unchanged" \
  || bad "the refused contact leaves the row unchanged" "stored: ${stored:-nothing}"

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.contact_email=" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "an empty contact email is accepted" \
  || bad "an empty contact email is accepted" "HTTP $status: $body"
signin_no_contact="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=en")"
case "$signin_no_contact" in
  *'mailto:'*) bad "an empty contact email removes the mailto link" "the footer still carries a mailto link" ;;
  *) ok "an empty contact email removes the mailto link" ;;
esac
# The default locale serves requests that name no language; an unsupported locale is refused.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locale_default=en" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "an implemented locale is accepted as the default" \
  || bad "an implemented locale is accepted as the default" "HTTP $status: $body"
signin_default_locale="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin")"
case "$signin_default_locale" in
  *'<html lang="en"'*) ok "a request with no language preference gets the configured default locale" ;;
  *) bad "a request with no language preference gets the configured default locale" "the sign-in page is not English by default" ;;
esac
signin_explicit_locale="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin?lang=th")"
case "$signin_explicit_locale" in
  *'<html lang="th"'*) ok "an explicit lang query still wins over the default locale" ;;
  *) bad "an explicit lang query still wins over the default locale" "?lang=th did not render Thai" ;;
esac
signin_browser_locale="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" -H "Accept-Language: th-TH,th;q=0.9" "http://127.0.0.1:$listen_port/signin")"
case "$signin_browser_locale" in
  *'<html lang="th"'*) ok "a browser language preference still wins over the default locale" ;;
  *) bad "a browser language preference still wins over the default locale" "Accept-Language: th did not render Thai" ;;
esac

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locale_default=fr" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "an unsupported default locale is refused" \
  || bad "an unsupported default locale is refused" "HTTP $status: $body"
case "$body" in
  *site.locale_default*) ok "the refusal names the default locale field" ;;
  *) bad "the refusal names the default locale field" "got: ${body:-nothing}" ;;
esac
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.locale_default'")"
[ "$stored" = "en" ] && ok "the refused default locale leaves the row unchanged" \
  || bad "the refused default locale leaves the row unchanged" "stored: ${stored:-nothing}"

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locale_default=th" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "the default locale is restored" \
  || bad "the default locale is restored" "HTTP $status: $body"
# Declared locales are configurable: a new language is added to site.locales and English is the base copy.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locales=en,th,ja" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a comma-separated locale list is accepted" \
  || bad "a comma-separated locale list is accepted" "HTTP $status: $body"
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locale_default=ja" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a locale listed in site.locales is accepted as the default" \
  || bad "a locale listed in site.locales is accepted as the default" "HTTP $status: $body"
signin_ja="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/signin")"
case "$signin_ja" in
  *'<html lang="ja"'*) ok "a no-preference visitor gets the declared default language" ;;
  *) bad "a no-preference visitor gets the declared default language" "the page is not lang=ja" ;;
esac
case "$signin_ja" in
  *'Sign in'*) ok "a locale without its own dictionary uses the English base copy" ;;
  *) bad "a locale without its own dictionary uses the English base copy" "the page has no English base label" ;;
esac

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locales=en,th" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "a locale list that drops the default locale is refused" \
  || bad "a locale list that drops the default locale is refused" "HTTP $status: $body"
case "$body" in
  *site.locale_default*) ok "the refusal names the default locale field" ;;
  *) bad "the refusal names the default locale field" "got: ${body:-nothing}" ;;
esac
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.locales'")"
[ "$stored" = "en,th,ja" ] && ok "the refused locale list leaves the row unchanged" \
  || bad "the refused locale list leaves the row unchanged" "stored: ${stored:-nothing}"

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locales=th,th" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "a duplicate locale in the list is refused" \
  || bad "a duplicate locale in the list is refused" "HTTP $status: $body"
case "$body" in
  *site.locales*) ok "the refusal names the locales field" ;;
  *) bad "the refusal names the locales field" "got: ${body:-nothing}" ;;
esac

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locales=th,en" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "the default locale must be changed before its locale is removed" \
  || bad "the default locale must be changed before its locale is removed" "HTTP $status: $body"
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locale_default=th" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "the default locale returns to Thai" \
  || bad "the default locale returns to Thai" "HTTP $status: $body"
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.locales=th,en" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "the locale list returns to th,en" \
  || bad "the locale list returns to th,en" "HTTP $status: $body"
# The site timezone is validated as an IANA zone and stored for startup use.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.timezone=UTC" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a known IANA timezone is accepted" \
  || bad "a known IANA timezone is accepted" "HTTP $status: $body"
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.timezone=Mars/Olympus" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "an unknown IANA timezone is refused" \
  || bad "an unknown IANA timezone is refused" "HTTP $status: $body"
case "$body" in
  *site.timezone*) ok "the refusal names the timezone field" ;;
  *) bad "the refusal names the timezone field" "got: ${body:-nothing}" ;;
esac
stored="$(psql_db -c "SELECT value_text FROM settings WHERE key = 'site.timezone'")"
[ "$stored" = "UTC" ] && ok "the refused timezone leaves the row unchanged" \
  || bad "the refused timezone leaves the row unchanged" "stored: ${stored:-nothing}"
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.timezone=Asia/Bangkok" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "the timezone is restored" \
  || bad "the timezone is restored" "HTTP $status: $body"
# Maintenance mode pauses public pages with 503 while health, metrics, static and the admin listener stay up.
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.maintenance_message=Scheduled <script>m(1)</script>" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "a maintenance message is accepted" \
  || bad "a maintenance message is accepted" "HTTP $status: $body"
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.maintenance_message=Line"$'\n'"Break" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "400" ] && ok "a maintenance message carrying a control character is refused" \
  || bad "a maintenance message carrying a control character is refused" "HTTP $status: $body"
case "$body" in
  *site.maintenance_message*) ok "the refusal names the maintenance message field" ;;
  *) bad "the refusal names the maintenance message field" "got: ${body:-nothing}" ;;
esac
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.maintenance_mode=true" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "maintenance mode is switched on" \
  || bad "maintenance mode is switched on" "HTTP $status: $body"
status="$(curl -s --max-time 20 -o "$work/maint.body" -D "$work/maint.headers" -w '%{http_code}' \
  "http://127.0.0.1:$listen_port/signin?lang=en")"
[ "$status" = "503" ] && ok "a public page answers 503 while maintenance is on" \
  || bad "a public page answers 503 while maintenance is on" "HTTP $status"
if grep -qi '^retry-after: 300' "$work/maint.headers"; then
  ok "the maintenance answer carries Retry-After"
else
  bad "the maintenance answer carries Retry-After" "$(grep -i '^retry-after:' "$work/maint.headers" || echo 'header missing')"
fi
case "$(cat "$work/maint.body")" in
  *'&lt;script&gt;m(1)&lt;/script&gt;'*) ok "the maintenance page renders the message escaped" ;;
  *) bad "the maintenance page renders the message escaped" "the message is missing or unescaped" ;;
esac
case "$(cat "$work/maint.body")" in
  *'<script>m(1)</script>'*) bad "the maintenance page never runs stored markup" "a raw script tag is present" ;;
  *) ok "the maintenance page never runs stored markup" ;;
esac
status="$(curl -s --max-time 20 -o /dev/null -w '%{http_code}' "http://127.0.0.1:$listen_port/healthz")"
[ "$status" = "200" ] && ok "healthz stays available during maintenance" \
  || bad "healthz stays available during maintenance" "HTTP $status"
status="$(curl -s --max-time 20 -o /dev/null -w '%{http_code}' "http://127.0.0.1:$listen_port/metrics")"
[ "$status" = "200" ] && ok "metrics stays available during maintenance" \
  || bad "metrics stays available during maintenance" "HTTP $status"
reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$panel_port/settings" \
  --data-urlencode "site.maintenance_mode=false" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"
[ "$status" = "303" ] && ok "the admin listener can switch maintenance mode off" \
  || bad "the admin listener can switch maintenance mode off" "HTTP $status: $body"
status="$(curl -s --max-time 20 -o /dev/null -w '%{http_code}' "http://127.0.0.1:$listen_port/signin")"
[ "$status" = "200" ] && ok "public pages return after maintenance is switched off" \
  || bad "public pages return after maintenance is switched off" "HTTP $status"
# The page a person lands on says a secret is stored and that it is sealed; it never renders the value.
# The page needs settings:read, which the writing session's role now holds, and it shows one group at a time: fetch the
# mail group, where the secret is rendered.
page="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/settings?group=mail")"
case "$page" in
  *sealed*) ok "the settings page renders the secret as sealed" ;;
  *) bad "the settings page renders the secret as sealed" "the page has no sealed marker" ;;
esac
case "$page" in
  *hunter2*) bad "the settings page renders no part of the secret" "the page repeats hunter2" ;;
  *) ok "the settings page renders no part of the secret" ;;
esac

# The page offers only what a service reads and states what each change costs (ADR 0054 §5).
page_site="$(curl -s --max-time 20 -H "Cookie: cms_session=$writer_session" "http://127.0.0.1:$listen_port/settings?group=site")"
case "$page_site" in
  *'name="site.name"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.name is missing" ;;
esac
case "$page_site" in
  *'name="site.tagline"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.tagline is missing" ;;
esac
case "$page_site" in
  *'name="site.base_url"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.base_url is missing" ;;
esac
case "$page_site" in
  *'name="site.contact_email"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.contact_email is missing" ;;
esac
case "$page_site" in
  *'name="site.locale_default"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.locale_default is missing" ;;
esac
case "$page_site" in
  *'name="site.locales"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.locales is missing" ;;
esac
case "$page_site" in
  *'name="site.timezone"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.timezone is missing" ;;
esac
case "$page_site" in
  *'name="site.maintenance_mode"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.maintenance_mode is missing" ;;
esac
case "$page_site" in
  *'name="site.maintenance_message"'*) ok "a setting a service reads is offered" ;;
  *) bad "a setting a service reads is offered" "site.maintenance_message is missing" ;;
esac
case "$page_site" in
  *'name="site.announcement"'*) bad "a catalogued-but-unread setting is not offered" "site.announcement is on the page" ;;
  *) ok "a catalogued-but-unread setting is not offered" ;;
esac
missing="$(printf '%s' "$page_site" | python3 -c '
import re, sys
html = sys.stdin.read()
rows = re.findall(r"<p class=\"mb-1 text-xs opacity-70\"([^>]*)>", html)
print(sum(1 for r in rows if not all(a in r for a in ("data-scope=", "data-permission=", "data-effect=", "data-sealed="))))
')"
[ "$missing" = "0" ] && [ -n "$page_site" ] && ok "every offered setting states its scope, permission, effect and whether it is sealed" \
  || bad "every offered setting states its scope, permission, effect and whether it is sealed" "$missing row(s) short a fact"
case "$page_site" in
  *"takes effect immediately"*|*"after the api service restarts"*) ok "a change states what it costs before it is made" ;;
  *) bad "a change states what it costs before it is made" "no effect sentence on the page" ;;
esac

tier="$(psql_db -c "SELECT tier FROM settings WHERE key = 'mail.password'")"
[ "$tier" = "secret" ] && ok "the row carries the catalogue's secret tier" \
  || bad "the row carries the catalogue's secret tier" "tier: ${tier:-missing}"

audited="$(psql_db -c "SELECT new_value FROM settings_audit WHERE key = 'mail.password' ORDER BY id DESC LIMIT 1")"
[ "$audited" = "<redacted>" ] && ok "the audit row records the change without the value" \
  || bad "the audit row records the change without the value" "audit holds: ${audited:-nothing}"

health="$(curl -fsS --max-time 20 "http://127.0.0.1:$listen_port/healthz" 2>&1)"
metrics="$(curl -fsS --max-time 20 "http://127.0.0.1:$listen_port/metrics" 2>&1)"
case "$health$metrics" in
  *hunter2*) bad "no route returns the secret" "a route body carries it" ;;
  *) ok "no route returns the secret" ;;
esac

before="$(psql_db -c "SELECT count(*) FROM settings")"
status="$(curl -s -o /dev/null -w '%{http_code}' --max-time 20 \
  -X POST "http://127.0.0.1:$listen_port/settings" --data "site.registration_open=true")"
[ "$status" = "403" ] && ok "a request with no session is refused" \
  || bad "a request with no session is refused" "HTTP $status"
count="$(psql_db -c "SELECT count(*) FROM settings")"
[ "$count" = "$before" ] && ok "the request with no session wrote no row" \
  || bad "the request with no session wrote no row" "$before -> $count row(s)"

status="$(curl -s -o /dev/null -w '%{http_code}' --max-time 20 \
  -X POST "http://127.0.0.1:$listen_port/settings" --data "site.registration_open=true" \
  -H "Cookie: cms_session=$reader_session")"
[ "$status" = "403" ] && ok "a live session without settings:write is refused" \
  || bad "a live session without settings:write is refused" "HTTP $status"
count="$(psql_db -c "SELECT count(*) FROM settings")"
[ "$count" = "$before" ] && ok "the request without the capability wrote no row" \
  || bad "the request without the capability wrote no row" "$before -> $count row(s)"

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.registration_domain_allowlist=half.example" \
  --data-urlencode "mail.port=not-a-port" \
  -H "Cookie: cms_session=$writer_session")"
status="$(printf '%s' "$reply" | tail -1)"
body="$(printf '%s' "$reply" | head -n -1)"

[ "$status" = "400" ] && ok "a value that is wrong for its kind is refused" \
  || bad "a value that is wrong for its kind is refused" "HTTP $status: $body"

case "$body" in
  *mail.port*) ok "the refusal names the field apply_settings refused" ;;
  *) bad "the refusal names the field apply_settings refused" "got: ${body:-nothing}" ;;
esac

allowlist="$(psql_db -c "SELECT count(*) FROM settings WHERE key = 'site.registration_domain_allowlist'")"
port_row="$(psql_db -c "SELECT count(*) FROM settings WHERE key = 'mail.port'")"
[ "$allowlist" = "0" ] && [ "$port_row" = "0" ] \
  && ok "the refused form wrote none of its fields" \
  || bad "the refused form wrote none of its fields" "allowlist $allowlist row(s), port $port_row row(s)"

# A settings change costs one partial response. A fragment request is answered with the region the change touched,
# and that answer is not a page: the shell the reader is already looking at is not rendered again.
before_region="$(psql_db -c 'SELECT version FROM settings_meta')"
reply="$(curl -s --max-time 20 -D "$work/region-headers" -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/settings" \
  --data-urlencode "site.name=CMS Learn Region" \
  -H "Cookie: cms_session=$writer_session" \
  -H "HX-Request: true")"
status="$(printf '%s' "$reply" | tail -1)"
region="$(printf '%s' "$reply" | head -n -1)"

[ "$status" = "200" ] && ok "a fragment request is answered with the region, not a redirect" \
  || bad "a fragment request is answered with the region, not a redirect" "HTTP $status: $region"

case "$region" in
  *'<!doctype'*|*'<html'*|*'<header'*) bad "the answer is a fragment, not a page" "the body carries the shell" ;;
  *) ok "the answer is a fragment, not a page" ;;
esac
case "$region" in
  *'id="settings-region"'*) ok "the fragment names the element a repaint replaces" ;;
  *) bad "the fragment names the element a repaint replaces" "got: ${region:-nothing}" ;;
esac
case "$region" in
  *'data-group="site"'*) ok "the fragment names the group the change touched" ;;
  *) bad "the fragment names the group the change touched" "got: ${region:-nothing}" ;;
esac
case "$region" in
  *'CMS Learn Region'*) ok "the fragment carries the value the change wrote" ;;
  *) bad "the fragment carries the value the change wrote" "got: ${region:-nothing}" ;;
esac

version_header="$(grep -i '^x-cms-settings-version:' "$work/region-headers" | tr -d '\r' | cut -d' ' -f2 | tail -1)"
case "$version_header" in
  ''|*[!0-9]*) bad "the fragment names the settings version it answers from" "header: ${version_header:-missing}" ;;
  *) [ "$version_header" -ge "$before_region" ] \
       && ok "the fragment names the settings version it answers from ($before_region or later)" \
       || bad "the fragment names the settings version it answers from" "header $version_header, row $before_region before the write" ;;
esac

# The same region is asked for directly, so a client that repaints without a write costs one element too.
status="$(curl -s -o "$work/region-get" -w '%{http_code}' --max-time 20 \
  -H "Cookie: cms_session=$writer_session" \
  "http://127.0.0.1:$listen_port/settings/region?group=mail")"
[ "$status" = "200" ] && ok "the page server answers a region request for one group" \
  || bad "the page server answers a region request for one group" "HTTP $status"
case "$(cat "$work/region-get" 2>/dev/null || true)" in
  *'name="mail.password"'*) ok "the region carries the group's fields" ;;
  *) bad "the region carries the group's fields" "no mail.password field" ;;
esac
case "$(cat "$work/region-get" 2>/dev/null || true)" in
  *'<!doctype'*) bad "the region is not a page" "the body carries the shell" ;;
  *) ok "the region is not a page" ;;
esac
case "$(cat "$work/region-get" 2>/dev/null || true)" in
  *hunter2*) bad "the region renders no part of the secret" "the body repeats hunter2" ;;
  *) ok "the region renders no part of the secret" ;;
esac

status="$(curl -s -o /dev/null -w '%{http_code}' --max-time 20 \
  "http://127.0.0.1:$listen_port/settings/region?group=site")"
[ "$status" = "401" ] && ok "a region request with no session is refused" \
  || bad "a region request with no session is refused" "HTTP $status"

# The page is unchanged: the same route the reader navigates to still renders the whole document.
case "$page_site" in
  *'<!doctype html'*) ok "the page route still renders the whole page" ;;
  *) bad "the page route still renders the whole page" "the page carries no doctype" ;;
esac

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
