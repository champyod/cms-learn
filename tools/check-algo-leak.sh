#!/usr/bin/env bash
# The algorithm-leak gate: a title or a statement that names the intended approach is refused, whether or not
# misdirection is enabled (ADR 0031 §2, ADR 0036 §3). A technique is matchable by its topic id, its English
# label, its Thai label and the acronym of that label, so "Dijkstra", "Shortest paths" and the Thai label are one
# rule rather than three spellings a writer can dodge.
#
# The rule lives in generator/src/statement_leak.cpp and the program is compiled from this tree on every run, so a
# defect planted in the rule makes this gate go red instead of passing on an older binary.
#
# A fixture directory holds: locales.txt (one language tag per line), technique.txt (the topic id), and
# title.<tag>.txt and statement.<tag>.txt for every tag the set declares. The labels come from content/topics.json,
# the one place a topic id is defined; the gate names no language, so a set is checked exactly as it ships.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

die() { printf 'check:algo-leak FAILED: %s\n' "$*" >&2; exit 1; }
ok() { printf '  [ok]   %s\n' "$1"; }

cxx="${CXX:-g++}"
command -v "$cxx" >/dev/null 2>&1 || die "no C++ compiler at $cxx"
command -v bun >/dev/null 2>&1 || die "bun is not installed, so the vocabulary cannot be read"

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
    printf 'check:algo-leak COULD NOT RUN: the check could not compile because a path it needs is missing — the compiler asked for %s; install the pinned source dependencies with tools/bench/supply-chain/install-source-deps.sh [prefix] and set CMAKE_PREFIX_PATH to that prefix\n' "$missing" >&2
    exit 2
  fi
  printf 'check:algo-leak COULD NOT RUN: the check could not compile the leak rule: %s\n' "$(printf '%s\n' "$output" | head -1)" >&2
  exit 2
}
compile_rule

names_of() { # <topic id>
  ( cd "$repo" && bun -e '
      const id = process.argv[1];
      const vocabulary = JSON.parse(require("node:fs").readFileSync("content/topics.json", "utf8"));
      const topic = vocabulary.topics.find((entry) => entry.id === id);
      if (topic === undefined) process.exit(3);
      process.stdout.write([topic.id, topic.en, topic.th].join("\n"));
    ' "$1" )
}

compare() { # <fixture directory>
  local directory="$1" locale kind
  [ -f "$directory/technique.txt" ] || die "the fixture $directory holds no technique.txt"
  [ -f "$directory/locales.txt" ] || die "the fixture $directory holds no locales.txt"
  local id
  id="$(sed -n '1p' "$directory/technique.txt")"
  [ -n "$id" ] || die "the fixture $directory names no technique"
  local resolved
  resolved="$(names_of "$id")" || die "content/topics.json does not define the technique \"$id\""
  local fields=()
  while IFS= read -r line; do fields+=("$line"); done <<<"$resolved"
  while IFS= read -r locale; do
    [ -n "$locale" ] || continue
    for kind in title statement; do
      [ -f "$directory/$kind.$locale.txt" ] \
        || die "the fixture $directory declares $locale but holds no $kind.$locale.txt"
    done
  done <"$directory/locales.txt"
  "$work/leak" algo "$directory" "${fields[0]}" "${fields[1]}" "${fields[2]}" -
}

expect_clean() { # <fixture directory>
  local output status
  output="$(compare "$1" 2>&1)" && status=0 || status=$?
  if [ "$status" -ne 0 ]; then
    printf '%s\n' "$output" >&2
    die "$1 names the approach, but the fixture is the clean control"
  fi
  ok "$1 names no intended approach"
}

expect_refused() { # <fixture directory> <what the fixture breaks>
  local output status
  output="$(compare "$1" 2>&1)" && status=0 || status=$?
  if [ "$status" -eq 0 ]; then
    die "$1 names the approach and was accepted ($2)"
  fi
  printf '%s\n' "$output" | grep -q 'names the intended approach' \
    || die "$1 was refused without naming what it names: $output"
  ok "$2 is refused: $(printf '%s' "$output" | head -1)"
}

if [ "$#" -gt 0 ]; then
  [ -d "$1" ] || die "no fixture directory at $1"
  output="$(compare "$1" 2>&1)" && status=0 || status=$?
  if [ "$status" -ne 0 ]; then
    printf '%s\n' "$output" >&2
    die "$1 names the intended approach"
  fi
  ok "$1 names no intended approach"
  printf '\nthe fixture names no intended approach\n'
  exit 0
fi

clean="$work/clean"
mkdir -p "$clean"
printf '%s\n' "en" "th" >"$clean/locales.txt"
printf '%s\n' "dp" >"$clean/technique.txt"
printf '%s\n' "Counting the ways" >"$clean/title.en.txt"
printf '%s\n' "การนับจำนวนวิธี" >"$clean/title.th.txt"
printf '%s\n' "# Counting the ways" "" "You are given n and must print the number of ways." >"$clean/statement.en.txt"
printf '%s\n' "# การนับจำนวนวิธี" "" "กำหนดค่า n แล้วพิมพ์จำนวนวิธีทั้งหมด" >"$clean/statement.th.txt"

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
printf '%s\n' "Compter les façons" >"$english_and_french/title.fr.txt"
printf '%s\n' "# Compter les façons" "" "On vous donne n et le nombre de façons à imprimer." \
  >"$english_and_french/statement.fr.txt"
expect_clean "$english_and_french"

leaked_title="$work/leaked-title"
cp -R "$clean" "$leaked_title"
printf '%s\n' "Dynamic Programming on a Grid" >"$leaked_title/title.en.txt"
expect_refused "$leaked_title" "the English label in a title"

leaked_id="$work/leaked-id"
cp -R "$clean" "$leaked_id"
printf '%s\n' "# Counting the ways" "" "Build a dp table over the values and add it up." >"$leaked_id/statement.en.txt"
expect_refused "$leaked_id" "the topic id in a statement"

leaked_thai="$work/leaked-thai"
cp -R "$clean" "$leaked_thai"
printf '%s\n' "การนับจำนวนวิธี" "" "ใช้การโปรแกรมพลวัตกับค่าที่กำหนด" >"$leaked_thai/statement.th.txt"
expect_refused "$leaked_thai" "the Thai label in a statement"

leaked_french="$work/leaked-french"
cp -R "$english_and_french" "$leaked_french"
printf '%s\n' "# Compter les façons" "" "On construit une table de Dynamic programming." \
  >"$leaked_french/statement.fr.txt"
expect_refused "$leaked_french" "the English label in a French statement"

printf '\nthe clean controls pass, and the label, the id, the Thai label and a French statement are refused\n'
