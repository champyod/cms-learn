#!/usr/bin/env bash
# The identity gate: a tracked file names no machine and carries no real address.
#
# Machine-specific values — a private host, its user, its home path — are governed by location, not by
# flags: they never enter a tracked file, so the operator's list of them is read from the file
# CMS_IDENTITY_FILE names and stays outside the repository. An address shape is checked against the
# documentation ranges, so a real address cannot pass as an example. A four-part number with a
# version suffix (+, ~, -, %2B, %2D, %7E) or repeated as such in the same file is a version, not an
# address. The gate ends by planting a real
# address, a masking placeholder and an identity term, and requires its own detector to refuse each
# one: a green run proves the check discriminates rather than merely passing.
#
# Usage: bash tools/check-identity.sh [--root DIR] [--file FILE]
set -euo pipefail

readonly ALLOWED_V4_PREFIXES=("0.0.0" "127.0.0" "192.0.2" "198.51.100" "203.0.113")
readonly ALLOWED_V6_PREFIXES=("2001:db8" "::1" "fe80")
readonly V4_SHAPE='(^|[^0-9.])([0-9]{1,3}\.){3}[0-9]{1,3}([^0-9.]|$)'
readonly V4_VERSION_SHAPE='([0-9]{1,3}\.){3}[0-9]{1,3}([+~%-]|%2[BbDd]|%7[Ee])'
readonly MASK_SHAPE='xx(\.[0-9a-zx]{1,3}){3}'

root=""
identity_file=""
selfcheck_work=""

fail() { printf 'identity gate FAILED: %s\n' "$*" >&2; exit 1; }

options() {
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --root)
        [ "$#" -ge 2 ] || fail "--root takes a directory"
        root="$2"; shift 2 ;;
      --file)
        [ "$#" -ge 2 ] || fail "--file takes a path"
        identity_file="$2"; shift 2 ;;
      *) fail "unknown argument '$1': expected --root DIR or --file FILE" ;;
    esac
  done
  root="${root:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}"
}

identity_terms() {
  local file="$1" term
  [ -n "$file" ] || return 0
  [ -r "$file" ] || fail "the identity file $file is not readable"
  while IFS= read -r term; do
    case "$term" in ''|'#'*) continue ;; esac
    printf '%s\n' "$term"
  done <"$file"
}

is_allowed_v4() {
  local quad="$1" prefix
  for prefix in "${ALLOWED_V4_PREFIXES[@]}"; do
    [[ "$quad" == "$prefix".* ]] && return 0
  done
  return 1
}

is_allowed_v6() {
  local token="$1" prefix
  for prefix in "${ALLOWED_V6_PREFIXES[@]}"; do
    [[ "$token" == "$prefix"* ]] && return 0
  done
  return 1
}

is_hardware_address() {
  local token="$1" group
  [ "$(printf '%s' "$token" | tr -cd ':' | wc -c)" -eq 5 ] || return 1
  local IFS=':'
  for group in $token; do
    [ "${#group}" -eq 2 ] || return 1
  done
  return 0
}

# A four-part number is an address only when every part is a byte; 999.1.2.3 is a version.
is_address_v4() {
  local quad="$1" part
  local IFS='.'
  for part in $quad; do
    [ "$part" -le 255 ] 2>/dev/null || return 1
  done
  return 0
}

report() { printf '%s:%s [!!] %s\n' "$1" "$2" "$3"; }

address_findings() {
  local file="$1" lineno text quad versions
  # Remember each suffixed quad in this file so a bare repeat of the same version also passes.
  versions="$(grep -oE "$V4_VERSION_SHAPE" "$file" |
    sed -E 's/([+~%-]|%2[BbDd]|%7[Ee])$//' | sort -u || true)"
  while IFS=: read -r lineno text; do
    while IFS= read -r quad; do
      [ -n "$quad" ] || continue
      is_address_v4 "$quad" || continue
      is_allowed_v4 "$quad" && continue
      if printf '%s\n' "$versions" | grep -Fxq -- "$quad"; then
        continue
      fi
      report "$file" "$lineno" "the real address $quad"
    done < <(printf '%s\n' "$text" | grep -oE "$V4_SHAPE" | sed -E 's/^[^0-9.]//; s/[^0-9.]$//')
  done < <(grep -InE '[0-9]{1,3}(\.[0-9]{1,3}){3}' "$file" || true)
}

address_shape_findings() {
  local file="$1" lineno text token groups
  while IFS=: read -r lineno text; do
    while IFS= read -r token; do
      [ -n "$token" ] || continue
      is_allowed_v6 "$token" && continue
      # A libpq host file and a clock both carry colons: only a compressed address, a full eight-group
      # address or a six-group hardware address is an address shape, so a DSN or a timestamp passes.
      case "$token" in
        *::*) report "$file" "$lineno" "the compressed address $token" ;;
      esac
      groups="$(printf '%s' "$token" | tr -cd ':' | wc -c)"
      if [ "$groups" -eq 7 ] || is_hardware_address "$token"; then
        report "$file" "$lineno" "the address-shaped token $token"
      fi
    done < <(printf '%s\n' "$text" | grep -oE '[0-9a-fA-F]{1,4}(:[0-9a-fA-F]{1,4}){2,}' || true)
  done < <(grep -InE '[0-9a-fA-F]{1,4}(:[0-9a-fA-F]{1,4}){2,}' "$file" || true)
}

mask_findings() {
  local file="$1" lineno
  while IFS=: read -r lineno _; do
    report "$file" "$lineno" "an anonymized address placeholder; delete the value or name the documentation range"
  done < <(grep -InE "$MASK_SHAPE" "$file" || true)
}

identity_findings() {
  local file="$1" term lineno
  shift
  for term in "$@"; do
    case "$term" in
      *[/.\ ]*)
        while IFS=: read -r lineno _; do
          report "$file" "$lineno" "the machine-specific value $term"
        done < <(grep -InF -- "$term" "$file" || true) ;;
      *)
        while IFS=: read -r lineno _; do
          report "$file" "$lineno" "the machine-specific value $term"
        done < <(grep -InwF -- "$term" "$file" || true) ;;
    esac
  done
}

scan_files() {
  local terms_file="$1"; shift
  local file terms
  terms=()
  while IFS= read -r term; do terms+=("$term"); done < <(identity_terms "$terms_file")
  for file in "$@"; do
    [ -f "$file" ] || continue
    address_findings "$file"
    address_shape_findings "$file"
    mask_findings "$file"
    [ "${#terms[@]}" -eq 0 ] || identity_findings "$file" "${terms[@]}"
  done
}

count_findings() { wc -l; }

selfcheck() {
  # The staged values are written in pieces so the file that carries the detector is not itself a
  # finding: a whole literal here would refuse the gate on its own tracked source.
  local quad="8.8.8"".8" mask="xx"".xx.xx.xx"
  selfcheck_work="$(mktemp -d)"
  trap 'rm -rf "$selfcheck_work"' EXIT
  local work="$selfcheck_work"
  # The staged defect reaches every branch: a real address, the banned placeholder, and a term.
  printf 'peer at %s and %s with zz-identity-probe\n' "$quad" "$mask" >"$work/plant.md"
  printf 'peer at 192.0.2.10, 2001:db8::1 and 127.0.0.1\n' >"$work/control.md"
  printf 'zz-identity-probe\n' >"$work/terms.txt"

  local findings
  findings="$(scan_files "$work/terms.txt" "$work/plant.md" | count_findings || true)"
  [ "$findings" -eq 3 ] || fail "the self-check found $findings of the 3 planted defects; the detector does not discriminate"
  printf '  [ok]   a real address, the banned placeholder and an identity term are each refused\n'

  findings="$(scan_files "$work/terms.txt" "$work/control.md" | count_findings || true)"
  [ "$findings" -eq 0 ] || fail "the self-check found $findings finding(s) in the control; documentation ranges are refused"
  printf '  [ok]   the documentation ranges and loopback are accepted\n'

  local version_quad="21.0.13"".1"
  printf 'versions: %s+2-1~deb13u1, %s%%2B2-1~deb13u1, %s~deb13u1, %s-2, (%s), %s%%7Edeb13u1\n' \
    "$version_quad" "$version_quad" "$version_quad" "$version_quad" "$version_quad" \
    "$version_quad" >"$work/versions.md"
  findings="$(scan_files "$work/terms.txt" "$work/versions.md" | count_findings || true)"
  [ "$findings" -eq 0 ] || fail "the self-check found $findings finding(s) in the version control; version-like tokens are refused"
  printf '  [ok]   version-like tokens are accepted\n'

  local private_a="10.20.30"".40" private_b="172.16.5"".4"
  printf 'hosts %s and %s\n' "$private_a" "$private_b" >"$work/private.md"
  findings="$(scan_files "$work/terms.txt" "$work/private.md" | count_findings || true)"
  [ "$findings" -eq 2 ] || fail "the self-check found $findings of the 2 private addresses; the detector must refuse host addresses"
  printf '  [ok]   private host addresses are refused\n'

  local mixed_quad="8.4.4"".4"
  printf 'peer at %s with version %s+2-1~deb13u1\n' "$mixed_quad" "$version_quad" >"$work/mixed.md"
  findings="$(scan_files "$work/terms.txt" "$work/mixed.md" | count_findings || true)"
  [ "$findings" -eq 1 ] || fail "the self-check found $findings finding(s) beside a version; a real address next to a version is missed"
  printf '  [ok]   a real address beside a version is still refused\n'
}

main() {
  options "$@"
  local terms source
  source="${identity_file:-${CMS_IDENTITY_FILE:-}}"
  terms="$(identity_terms "$source" | wc -l | tr -d ' ')"
  local files=()
  while IFS= read -r file; do files+=("$file"); done < <(git -C "$root" ls-files)

  local findings
  findings="$(cd "$root" && scan_files "$source" "${files[@]}" || true)"
  if [ -n "$findings" ]; then
    printf "%s\n" "$findings" >&2
    fail "$(printf "%s\n" "$findings" | wc -l | tr -d " ") finding(s) above name a machine or a real address"
  fi
  printf 'identity gate: %d tracked file(s), %d identity term(s) from %s, 0 finding(s)\n' "${#files[@]}" "$terms" "${source:-unset}"

  selfcheck
  printf 'identity gate: 3 planted defect(s) refused, 0 allowed\n'
}

main "$@"
