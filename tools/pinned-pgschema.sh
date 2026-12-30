#!/usr/bin/env bash
# The one place that decides which `pgschema` runs.
#
# The committed plan in deploy/plan is only comparable to a render made by the version that rendered it. A
# gate that takes whatever is first on PATH therefore fails as "drift" on a host where the tool was upgraded,
# which says nothing about the plan and everything about the host. This resolves the version
# docs/dependencies.md pins, and when the only binary it can find is another version it refuses — before
# `initdb`, before a render and before an apply — naming both versions and where the pin is written.
#
# Sourced by tools/apply-plan.sh, tools/check-schema.sh and tools/render-plan.sh. It sets:
#   pgschema_bin   absolute path to a binary that reports the pinned version
# and exits non-zero otherwise. It never falls back to another version: a fallback is how the plan silently
# stops matching its own render.

cms_pgschema_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# CMSLEARN_PGSCHEMA_DOC lets a caller that mounts the pin somewhere else point at it; the default is the
# checkout layout the schema container reproduces (/app/tools/../docs/dependencies.md).
cms_pgschema_doc="${CMSLEARN_PGSCHEMA_DOC:-$cms_pgschema_dir/../docs/dependencies.md}"
cms_pgschema_plan="$cms_pgschema_dir/../deploy/plan"
# Release asset digest verified by the schema image and by `--install`.
cms_pgschema_sha256="abce75a704ce411a8f9d1dcc786573d7e0e6dcc6b060a0e6b66a1550ed734bdb"

cms_pgschema_refuse() {
  printf 'schema tool refused: %s\n' "$*" >&2
  exit 1
}

# The migrate step reads the plan it applies, the wrapper that applies it, and the pin. Every missing one is
# named here, before the tool is resolved: a mount that points at nothing is a deployment defect, not a
# pgschema error with a path that does not exist.
cms_pgschema_inputs() {
  local missing=() path
  for path in "$cms_pgschema_doc" "$cms_pgschema_dir/apply-plan.sh" \
      "$cms_pgschema_plan/0001_init.json" "$cms_pgschema_plan/CHECKSUMS"; do
    [ -r "$path" ] || missing+=("$path")
  done
  if [ "${#missing[@]}" -gt 0 ]; then
    cms_pgschema_refuse "the migrate step cannot read what it runs:
$(printf '  - %s is missing\n' "${missing[@]}")
  the schema service mounts these from the checkout (docs/dependencies.md becomes /app/docs/dependencies.md);
  a mount that points at nothing is reported here rather than as a pgschema failure."
  fi
}

cms_pgschema_inputs

# The pin is the version column of the Tools table, so the document an operator reads and the version the
# gates demand are one fact rather than two.
cms_pgschema_pinned() {
  sed -n 's/^| *pgschema *| *\**\([0-9][0-9.]*\)\** *|.*/\1/p' "$cms_pgschema_doc" | head -1
}

cms_pgschema_reports() {  # cms_pgschema_reports <path> ; prints the version it reports, empty when it cannot
  "$1" --version 2>/dev/null | sed -n 's/.*\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\).*/\1/p' | head -1
}

# Best-effort discovery of a locally cached package: a convenience, never a requirement.
cms_pgschema_local_cache() {
  local pin="$1" dir candidate
  local caches=(
    "${XDG_DATA_HOME:-$HOME/.local/share}/cms-learn/tools"
    "$HOME/.cache/yay/pgschema-bin"
    "$HOME/.cache/paru/clone/pgschema-bin"
    /var/cache/pacman/pkg
    /var/cache/apt/archives
    /var/cache/dnf
    /var/cache/yum
    "$HOME/Library/Caches/Homebrew"
  )
  for dir in "${caches[@]}"; do
    [ -d "$dir" ] || continue
    for candidate in "$dir"/pgschema*"$pin"*; do
      [ -x "$candidate" ] || continue
      [ "$(cms_pgschema_reports "$candidate")" = "$pin" ] || continue
      printf '%s\n' "$candidate"
      return 0
    done
  done
  return 1
}

cms_pgschema_resolve() {
  local pin="${1:-}" candidate="" found="" looked=""
  [ -n "$pin" ] || pin="$(cms_pgschema_pinned)"
  [ -n "$pin" ] || cms_pgschema_refuse "docs/dependencies.md names no pgschema version; the pin lives in its Tools table"

  local candidates=()
  [ -n "${CMSLEARN_PGSCHEMA:-}" ] && candidates+=("$CMSLEARN_PGSCHEMA")
  local on_path
  on_path="$(command -v pgschema || true)"
  [ -n "$on_path" ] && candidates+=("$on_path")
  local cached=""
  cached="$(cms_pgschema_local_cache "$pin")" || cached=""
  [ -n "$cached" ] && candidates+=("$cached")

  for candidate in "${candidates[@]}"; do
    [ -x "$candidate" ] || continue
    found="$(cms_pgschema_reports "$candidate")"
    if [ "$found" = "$pin" ]; then
      pgschema_bin="$candidate"
      return 0
    fi
    looked="${looked}${looked:+, }$candidate (reports ${found:-no version})"
  done

  cms_pgschema_refuse "docs/dependencies.md pins pgschema ${pin}, and no binary reporting that version was found.
  looked at: ${looked:-nothing executable; set CMSLEARN_PGSCHEMA or put the pinned binary on PATH}
  the committed plan in deploy/plan was rendered by ${pin}, and a different version renders a different
  plan, so this refuses instead of reporting drift.
  how to obtain it: docs/dependencies.md, section \"Obtaining the pinned schema tool\"; then either
    export PATH=\"<dir>:\$PATH\"    (the version is checked, not the directory)
    export CMSLEARN_PGSCHEMA=<path>"
}

# `--install <dir>`: fetch the release this document pins, verify it against the digest the schema image
# builds from, and hand the caller a directory it can put on PATH. It is the same resolution afterwards, so a
# binary that reports another version fails at the pin rather than rendering a plan nobody committed.
cms_pgschema_install() {
  local dir="$1" pin sha url
  [ -n "$dir" ] || cms_pgschema_refuse "--install needs a directory to write into"
  pin="$(cms_pgschema_pinned)"
  [ -n "$pin" ] || cms_pgschema_refuse "docs/dependencies.md names no pgschema version"
  sha="$cms_pgschema_sha256"
  [ -n "$sha" ] || cms_pgschema_refuse "pinned-pgschema.sh names no PGSCHEMA_SHA256, so a download cannot be verified"
  for tool in curl sha256sum; do
    command -v "$tool" >/dev/null 2>&1 || cms_pgschema_refuse "$tool is required to install the pinned tool"
  done
  mkdir -p "$dir"
  url="https://github.com/pgplex/pgschema/releases/download/v${pin}/pgschema-${pin}-linux-amd64"
  curl -fsSL --retry 3 -o "$dir/pgschema" "$url" \
    || cms_pgschema_refuse "cannot download $url"
  if ! printf '%s  %s\n' "$sha" "$dir/pgschema" | sha256sum -c - >/dev/null 2>&1; then
    rm -f "$dir/pgschema"
    cms_pgschema_refuse "the release asset does not match the digest pinned-pgschema.sh carries: expected $sha"
  fi
  chmod 0555 "$dir/pgschema"
  CMSLEARN_PGSCHEMA="$dir/pgschema"
  cms_pgschema_resolve "$pin"
  printf '%s\n' "$dir"
}

if [ "${1:-}" = "--install" ]; then
  cms_pgschema_install "${2:-}"
  exit 0
fi

cms_pgschema_resolve "${CMSLEARN_PGSCHEMA_VERSION:-}"
