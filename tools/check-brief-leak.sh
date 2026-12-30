#!/usr/bin/env bash
# The brief-leak gate: a title or a statement that repeats eight English words, or thirty-two Thai characters, of
# the teacher's request or of the four texts the chosen plan holds is refused before a student reads it.
#
# The rule lives in generator/src/statement_leak.cpp and the program is compiled from this tree on every run, the
# way check-visibility.sh rebuilds its serving test: a defect planted in the rule makes this gate go red instead of
# passing on a binary built before the plant. With a fixture directory as its only argument the gate compares that
# directory; with none it runs its own fixtures and asserts each answer (ADR 0035 §4).
#
# A fixture directory holds: locales.txt (one language tag per line), brief.txt, description.txt,
# plan-approach.txt, plan-complexity.txt, plan.txt, plan-reason.txt, and title.<tag>.txt and statement.<tag>.txt for
# every tag the set declares. English is always declared (ADR 0014); the gate knows no other language, so a set is
# checked exactly as it ships — one language or several.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

die() { printf 'check:brief-leak FAILED: %s\n' "$*" >&2; exit 1; }
ok() { printf '  [ok]   %s\n' "$1"; }

cxx="${CXX:-g++}"
command -v "$cxx" >/dev/null 2>&1 || die "no C++ compiler at $cxx"

cat >"$work/main.cpp" <<'CPP'
#include <cms/generate/statement.hpp>

int main(int argc, char** argv) {
  return cms::generate::leak_command(argc, argv);
}
CPP

compile_rule() {
  local output status missing include_args=()
  local prefixes=()
  if [ -n "${CMAKE_PREFIX_PATH:-}" ]; then
    IFS=':' read -r -a prefixes <<<"$CMAKE_PREFIX_PATH"
  fi
  prefixes+=(/usr/local /usr)
  for include_dir in "${prefixes[@]}"; do
    [ -d "$include_dir/include" ] && include_args+=("-I$include_dir/include")
  done
  if command -v pkg-config >/dev/null 2>&1; then
    while IFS= read -r flag; do
      [ -n "$flag" ] && include_args+=("$flag")
    done < <(pkg-config --cflags-only-I libpq jsoncpp 2>/dev/null | tr ' ' '\n' || true)
  fi
  for include_dir in /usr/include/postgresql /usr/include/jsoncpp; do
    [ -d "$include_dir" ] && include_args+=("-I$include_dir")
  done
  output="$("$cxx" -std=c++26 -O1 -Wall -Wextra -Werror \
    -I"$repo/core/include" -I"$repo/db/include" -I"$repo/generator/include" -I"$repo/generator/src" \
    "${include_args[@]}" "$work/main.cpp" "$repo/generator/src/statement_leak.cpp" -o "$work/leak" 2>&1)" && status=0 || status=$?
  if [ "$status" -eq 0 ]; then return 0; fi
  missing="$(printf '%s\n' "$output" | sed -n 's/.*fatal error: \([^:]*\): No such file or directory.*/\1/p' | head -1)"
  if [ -n "$missing" ]; then
    printf 'check:brief-leak COULD NOT RUN: the check could not compile because a path it needs is missing — the compiler asked for %s; install the pinned source dependencies with tools/bench/supply-chain/install-source-deps.sh [prefix] and set CMAKE_PREFIX_PATH to that prefix\n' "$missing" >&2
    exit 2
  fi
  printf 'check:brief-leak COULD NOT RUN: the check could not compile the leak rule: %s\n' "$(printf '%s\n' "$output" | head -1)" >&2
  exit 2
}
compile_rule

compare() { # <fixture directory>
  local directory="$1" part locale kind
  local parts=(brief description plan-approach plan-complexity plan plan-reason)
  for part in "${parts[@]}"; do
    [ -f "$directory/$part.txt" ] || die "the fixture $directory holds no $part.txt"
  done
  [ -f "$directory/locales.txt" ] || die "the fixture $directory holds no locales.txt"
  while IFS= read -r locale; do
    [ -n "$locale" ] || continue
    for kind in title statement; do
      [ -f "$directory/$kind.$locale.txt" ] \
        || die "the fixture $directory declares $locale but holds no $kind.$locale.txt"
    done
  done <"$directory/locales.txt"
  "$work/leak" brief "$directory"
}

expect_clean() { # <fixture directory>
  local output status
  output="$(compare "$1" 2>&1)" && status=0 || status=$?
  if [ "$status" -ne 0 ]; then
    printf '%s\n' "$output" >&2
    die "$1 repeats the request, but the fixture is the clean control"
  fi
  ok "$1 repeats nothing from the request or the plan"
}

expect_refused() { # <fixture directory> <what the fixture breaks>
  local output status
  output="$(compare "$1" 2>&1)" && status=0 || status=$?
  if [ "$status" -eq 0 ]; then
    die "$1 repeats the request and was accepted ($2)"
  fi
  printf '%s\n' "$output" | grep -q 'repeats' \
    || die "$1 was refused without naming what it repeats: $output"
  ok "$2 is refused: $(printf '%s' "$output" | head -1)"
}

if [ "$#" -gt 0 ]; then
  [ -d "$1" ] || die "no fixture directory at $1"
  output="$(compare "$1" 2>&1)" && status=0 || status=$?
  if [ "$status" -ne 0 ]; then
    printf '%s\n' "$output" >&2
    die "$1 repeats the request or the plan"
  fi
  ok "$1 repeats nothing from the request or the plan"
  printf '\nthe fixture repeats nothing\n'
  exit 0
fi

clean="$work/clean"
mkdir -p "$clean"
printf '%s\n' "en" "th" >"$clean/locales.txt"
printf '%s\n' "An array task with questions about ranges of positions." >"$clean/brief.txt"
printf '%s\n' "Range sums." >"$clean/description.txt"
printf '%s\n' "prefix sums" >"$clean/plan-approach.txt"
printf '%s\n' "O(n)" >"$clean/plan-complexity.txt"
printf '%s\n' '{"approach":"prefix sums","n_max":200000}' >"$clean/plan.txt"
printf '%s\n' "the plan fits the declared bounds" >"$clean/plan-reason.txt"
printf '%s\n' "Range Sum Queries" >"$clean/title.en.txt"
printf '%s\n' "ผลรวมของช่วงข้อมูล" >"$clean/title.th.txt"
printf '%s\n' "# Range Sum Queries" "" "You are given n integers and a list of ranges; print the sum of each." \
  >"$clean/statement.en.txt"
printf '%s\n' "# ผลรวมของช่วงข้อมูล" "" "กำหนดจำนวนเต็ม n จำนวน แล้วพิมพ์ผลรวมของช่วงที่ถาม" >"$clean/statement.th.txt"

expect_clean "$clean"

english_only="$work/english-only"
cp -R "$clean" "$english_only"
printf '%s\n' "en" >"$english_only/locales.txt"
rm -f "$english_only/title.th.txt" "$english_only/statement.th.txt"
expect_clean "$english_only"

english_and_french="$work/english-and-french"
cp -R "$clean" "$english_and_french"
printf '%s\n' "en" "fr" >"$english_and_french/locales.txt"
rm -f "$english_and_french/title.th.txt" "$english_and_french/statement.th.txt"
printf '%s\n' "Somme des plages" >"$english_and_french/title.fr.txt"
printf '%s\n' "# Somme des plages" "" "On vous donne n entiers et une liste de plages." \
  >"$english_and_french/statement.fr.txt"
expect_clean "$english_and_french"

leaked_title="$work/leaked-title"
cp -R "$clean" "$leaked_title"
printf '%s\n' "An array task with questions about ranges of positions" >"$leaked_title/title.en.txt"
expect_refused "$leaked_title" "a title copied from the request"

leaked_statement="$work/leaked-statement"
cp -R "$clean" "$leaked_statement"
printf '%s\n' "# Range Sum Queries" "" \
  "An array task with questions about ranges of positions is described below, with the sums to print." \
  >"$leaked_statement/statement.en.txt"
expect_refused "$leaked_statement" "a statement copied from the request"

leaked_thai="$work/leaked-thai"
cp -R "$clean" "$leaked_thai"
printf '%s\n' "กำหนดอาร์เรย์ของจำนวนเต็มแล้วตอบคำถามเกี่ยวกับผลรวมของช่วงที่กำหนดให้ทุกคำถาม" \
  >"$leaked_thai/description.txt"
printf '%s\n' "# ผลรวมของช่วงข้อมูล" "" \
  "กำหนดอาร์เรย์ของจำนวนเต็มแล้วตอบคำถามเกี่ยวกับผลรวมของช่วงที่กำหนดให้ทุกคำถาม" >"$leaked_thai/statement.th.txt"
expect_refused "$leaked_thai" "a Thai statement copied from the request"

leaked_french="$work/leaked-french"
cp -R "$english_and_french" "$leaked_french"
printf '%s\n' "# Somme des plages" "" \
  "An array task with questions about ranges of positions is described below." >"$leaked_french/statement.fr.txt"
expect_refused "$leaked_french" "a French statement copied from the request"

printf '\nthe clean controls pass, and a copied title, statement, Thai sentence and French sentence are refused\n'
