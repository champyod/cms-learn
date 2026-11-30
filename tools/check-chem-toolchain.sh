#!/usr/bin/env bash
# The lab build host's toolchain: one directory, one PATH, one clear.
#
# The host's own compiler is older than the version every C++ target here is pinned to, and it is shared
# with other students: installing packages would change their builds and leave package databases, apt
# caches and logs behind that we could not fully remove. So the toolchain lives under `$HOME/.chem` only,
# is reached through PATH for one invocation at a time, and is deleted with one command when the work
# pauses or ends. Nothing outside that directory may be written, and no shell startup file may be edited.
#
# What `provision` puts there, and where:
#
#   bin/         the names on PATH: g++, gcc, cc, c++, cmake, clang, clang-tidy, bun
#   prefix/      the conda-forge prefix: gcc/gxx 16.2.0 (their impl packages) and cmake 3.31.8
#   llvm/        the signed LLVM 23.1.6 Linux X64 archive unpacked: clang-tidy is the version the C++
#                gate's findings were triaged against (ADR 0043)
#   bun/         the official bun 1.3.14 Linux X64 release, checked against its published digest
#   vcpkg/       the package registry at the baseline `api/vcpkg-configuration.json` names
#   src/         the checkout that is being built; its build trees live inside it, so the clear removes them
#   cache/       XDG_CACHE_HOME, TMPDIR and bun's cache: the one place a build may cache
#   bootstrap/   the micromamba binary and the downloaded archives; the clear removes it with the rest
#   baseline/    what the home directory looked like before, so the clear can prove nothing was left behind
#
# The environment is per invocation and never written into a shell startup file. `env` prints it:
#
#   eval "$(tools/check-chem-toolchain.sh env)"
#   tools/check-chem-toolchain.sh check                 # the assertion a build must start with
#   cmake --build build/safety -j4 --target cms_bank
#
# `check` fails loudly and names every fact that is wrong, so a stale or half-provisioned directory cannot
# quietly fall back to the host's 11.4.0 compiler. `clear` deletes the directory and then proves that the
# home directory, the caches and the shell startup files are exactly as they were.
set -uo pipefail

readonly ROOT="${HOME}/.chem"
readonly BIN="${ROOT}/bin"
readonly PREFIX="${ROOT}/prefix"
readonly LLVM="${ROOT}/llvm"
readonly BUN="${ROOT}/bun/bun-linux-x64"
readonly VCPKG="${ROOT}/vcpkg"
readonly SOURCE="${ROOT}/src"
readonly CACHE="${ROOT}/cache"
readonly BOOTSTRAP="${ROOT}/bootstrap"
readonly BASELINE="${ROOT}/baseline"
readonly MAMBA_ROOT="${ROOT}/mamba"

readonly GCC_VERSION="16.2.0"
readonly CLANG_TIDY_VERSION="23.1.6"
readonly BUN_VERSION="1.3.14"
readonly CMAKE_VERSION="3.31.8"
readonly CMAKE_MINIMUM="3.28"
readonly VCPKG_BASELINE="ab9a05e70421507222d83861ac1a31be7e4272d4"

readonly MAMBA_VERSION="2.10.0-0"
readonly MAMBA_URL="https://github.com/mamba-org/micromamba-releases/releases/download/${MAMBA_VERSION}/micromamba-linux-64"
readonly MAMBA_SHA256="701f39c06f8e6a670a0e186c8479b9e5c0502a2f0cda6cef65d83bdd2875e8bd"
readonly LLVM_URL="https://github.com/llvm/llvm-project/releases/download/llvmorg-${CLANG_TIDY_VERSION}/LLVM-${CLANG_TIDY_VERSION}-Linux-X64.tar.xz"
readonly LLVM_SHA256="bd4d1c434ff69ef06d19e7934c04708da677e5f2eb51f5bcf052ab91818f0094"
readonly BUN_URL="https://github.com/oven-sh/bun/releases/download/bun-v${BUN_VERSION}/bun-linux-x64.zip"
readonly BUN_SHA256="951ee2aee855f08595aeec6225226a298d3fea83a3dcd6465c09cbccdf7e848f"

readonly CONDA_CHANNEL="conda-forge"
readonly CONDA_PACKAGES=(
  "gcc_linux-64=${GCC_VERSION}" "gxx_linux-64=${GCC_VERSION}"
  "gcc_impl_linux-64=${GCC_VERSION}" "gxx_impl_linux-64=${GCC_VERSION}"
  "cmake=${CMAKE_VERSION}" "zip=3.0"
)
# vcpkg builds some ports (libsodium among them) by running autoreconf, and Debian's autoconf-archive
# macros are not installed here; the prefix carries them, and its bin comes before the host's tools.
readonly CONDA_AUTOTOOLS=("autoconf" "automake" "libtool" "m4" "autoconf-archive")

readonly WATCHED_DIRS=(".cache" ".config" ".local" ".mamba" ".conda" ".npm")
readonly STARTUP_FILES=(".bashrc" ".bash_profile" ".bash_login" ".bash_logout" ".profile" ".zshrc")
readonly HOST_COMPILER="/usr/bin/g++"

say() { printf '\n===== %s\n' "$*"; }
warn() { printf '  [!!] %s\n' "$*" >&2; }

fail_with() {
  printf 'check-chem-toolchain: %s\n' "$*" >&2
  exit 1
}

# Every fact the check can be wrong about is collected, so one run names all of them instead of the first.
findings=0
assert_that() {
  local fact="$1" ok="$2" detail="${3:-}"
  if [ "$ok" -eq 1 ]; then
    printf '  [ok]   %s%s\n' "$fact" "${detail:+ ($detail)}"
  else
    printf '  [!!]   %s%s\n' "$fact" "${detail:+ ($detail)}"
    findings=$((findings + 1))
  fi
}

print_environment() {
  printf 'export PATH="%s:%s:$PATH"\n' "$BIN" "${PREFIX}/bin"
  printf 'export VCPKG_ROOT="%s"\n' "$VCPKG"
  printf 'export XDG_CACHE_HOME="%s"\n' "$CACHE"
  printf 'export TMPDIR="%s"\n' "${CACHE}/tmp"
  printf 'export BUN_INSTALL_CACHE_DIR="%s"\n' "${CACHE}/bun"
}

# The root itself is the one entry the clear is supposed to remove, so both listings leave it out and
# the comparison is about everything else.
# The baseline is the only reason a caller can trust a clear, so a refusal names the difference instead
# of only the verdict: an entry the run left behind is what the caller has to remove.
print_difference() {
  local label="$1" before="$2" after="$3" entry
  [ "$before" = "$after" ] && return 0
  printf '  %s differs from the baseline - a non-zero exit means the machine is not as it was found:\n' "$label"
  for entry in $after; do
    case " ${before} " in *" ${entry} "*) ;; *) printf '  + %s\n' "$entry" ;; esac
  done
  for entry in $before; do
    case " ${after} " in *" ${entry} "*) ;; *) printf '  - %s\n' "$entry" ;; esac
  done
}

home_entries() {
  (cd "$HOME" && ls -A) | grep -v -F -x "$(basename "$ROOT")" || true
}

download_verified() {
  local url="$1" digest="$2" target="$3"
  curl -fsSL --retry 3 --retry-delay 5 -o "$target" "$url" || fail_with "cannot download $url"
  printf '%s  %s\n' "$digest" "$target" | sha256sum -c - >/dev/null 2>&1 ||
    fail_with "$(basename "$target") does not match the digest the release publishes: expected $digest"
  printf '  [ok]   %s matches its published digest\n' "$(basename "$target")"
}

write_wrapper() {
  local name="$1" real="$2"
  printf '#!/bin/sh\nexec "%s" "$@"\n' "$real" >"${BIN}/${name}"
  chmod 0755 "${BIN}/${name}"
}

version_of() { "$@" 2>&1 | head -1; }

# The compiler the conda packages install carries the target triplet in its name; the project's CMake
# presets name plain `g++`, so the plain name is a wrapper over that binary.
conda_compiler() {
  local suffix="$1"
  local candidate
  candidate="$(find "${PREFIX}/bin" -maxdepth 1 -type f -name "*g${suffix}*" \
    \( -name "*-g${suffix}" -o -name "*-c${suffix}" -o -name "*-cc" \) 2>/dev/null | sort | head -1)"
  printf '%s' "$candidate"
}

check_path_and_versions() {
  say "PATH points at the provisioned toolchain, not at the host's tools"
  assert_that "the first entry on PATH is ${BIN}" "$([ "${PATH%%:*}" = "$BIN" ] && echo 1 || echo 0)" "${PATH%%:*}"
  assert_that "g++ resolves inside ${ROOT}" \
    "$(case "$(command -v g++ 2>/dev/null)" in "${ROOT}"/*) echo 1;; *) echo 0;; esac)" \
    "$(command -v g++ 2>/dev/null || echo absent)"
  assert_that "clang-tidy resolves inside ${ROOT}" \
    "$(case "$(command -v clang-tidy 2>/dev/null)" in "${ROOT}"/*) echo 1;; *) echo 0;; esac)" \
    "$(command -v clang-tidy 2>/dev/null || echo absent)"
  assert_that "cmake resolves inside ${ROOT}" \
    "$(case "$(command -v cmake 2>/dev/null)" in "${ROOT}"/*) echo 1;; *) echo 0;; esac)" \
    "$(command -v cmake 2>/dev/null || echo absent)"
  assert_that "autoreconf resolves inside ${ROOT}" \
    "$(case "$(command -v autoreconf 2>/dev/null)" in "${ROOT}"/*) echo 1;; *) echo 0;; esac)" \
    "$(command -v autoreconf 2>/dev/null || echo absent)"

  say "the pinned versions"
  local gxx_first
  gxx_first="$(version_of g++ --version)"
  assert_that "g++ reports ${GCC_VERSION}" "$(case "$gxx_first" in *"${GCC_VERSION}"*) echo 1;; *) echo 0;; esac)" "$gxx_first"
  local tidy_first
  tidy_first="$(clang-tidy --version 2>&1 | sed -n 's/^[[:space:]]*LLVM version //p' | head -1)"
  assert_that "clang-tidy reports LLVM ${CLANG_TIDY_VERSION}" \
    "$([ "$tidy_first" = "$CLANG_TIDY_VERSION" ] && echo 1 || echo 0)" "${tidy_first:-absent}"
  local bun_first
  bun_first="$(version_of bun --version)"
  assert_that "bun reports ${BUN_VERSION}" "$([ "$bun_first" = "$BUN_VERSION" ] && echo 1 || echo 0)" "${bun_first:-absent}"
  local cmake_first cmake_version
  cmake_first="$(version_of cmake --version | sed -n 's/^cmake version //p')"
  cmake_version="${cmake_first%%-*}"
  local major minor
  major="${cmake_version%%.*}"
  minor="$(printf '%s' "$cmake_version" | cut -d. -f2)"
  local minimum_major="${CMAKE_MINIMUM%%.*}"
  local minimum_minor="${CMAKE_MINIMUM#*.}"
  assert_that "cmake is at least ${CMAKE_MINIMUM}" \
    "$(if [ "${major:-0}" -gt "$minimum_major" ] ||
        { [ "${major:-0}" -eq "$minimum_major" ] && [ "${minor:-0}" -ge "$minimum_minor" ]; }; then echo 1; else echo 0; fi)" \
    "${cmake_first:-absent}"

  say "the package registry the configure presets need"
  assert_that "the vcpkg checkout is at ${VCPKG}" \
    "$([ -f "${VCPKG}/scripts/buildsystems/vcpkg.cmake" ] && echo 1 || echo 0)" "$VCPKG_BASELINE"
  assert_that "the checkout is at the baseline the manifest names" \
    "$(git -C "$VCPKG" rev-parse --verify -q HEAD 2>/dev/null | grep -q "$VCPKG_BASELINE" && echo 1 || echo 0)" \
    "$(git -C "$VCPKG" rev-parse --short HEAD 2>/dev/null || echo absent)"
}

# The clear runs from inside the directory it removes, and the search itself names that path, so the script's
# own shell and the search are filtered out: what is left is a process that really holds the directory.
holders() {
  pgrep -af "$ROOT" 2>/dev/null | grep -v -F "check-chem-toolchain.sh" | grep -v -F "pgrep -af" || true
}

provision() {
  say "credentials and the directory the work is confined to"
  printf '  user %s, home %s\n' "$(id -un)" "$HOME"
  [ "$(id -u)" -eq 0 ] && fail_with "the toolchain must not be provisioned as root: it belongs to $HOME"

  say "baseline: what the home directory, the caches and the startup files look like before"
  mkdir -p "$ROOT" "$BIN" "$CACHE/tmp" "$CACHE/bun" "$BOOTSTRAP" "$BASELINE" "${ROOT}/toolchain-home"
  home_entries >"${BASELINE}/home.entries"
  if [ -d "${HOME}/.cache" ]; then
    (cd "${HOME}/.cache" && ls -A) >"${BASELINE}/cache.entries"
  else
    printf 'absent\n' >"${BASELINE}/cache.entries"
  fi
  : >"${BASELINE}/startup.sha"
  local file
  for file in "${STARTUP_FILES[@]}"; do
    if [ -f "${HOME}/${file}" ]; then
      sha256sum "${HOME}/${file}" >>"${BASELINE}/startup.sha"
    fi
  done
  version_of "$HOST_COMPILER" --version >"${BASELINE}/host-compiler.txt"
  printf '%s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" >"${BASELINE}/started.txt"
  printf '  recorded %s files in %s and %s startup files\n' \
    "$(wc -l <"${BASELINE}/home.entries")" "${BASELINE}" "$(wc -l <"${BASELINE}/startup.sha")"
  printf '  the host compiler before the run: %s\n' "$(cat "${BASELINE}/host-compiler.txt")"

  say "micromamba ${MAMBA_VERSION}, downloaded, checked, and kept only inside ${ROOT}"
  download_verified "$MAMBA_URL" "$MAMBA_SHA256" "${BOOTSTRAP}/micromamba"
  chmod 0755 "${BOOTSTRAP}/micromamba"

  say "the conda-forge prefix: gcc/gxx ${GCC_VERSION}, cmake ${CMAKE_VERSION}, zip for vcpkg's bootstrap"
  if [ -x "${PREFIX}/bin/cmake" ] && [ -n "$(conda_compiler "++")" ]; then
    printf '  [ok]   %s already holds the pinned packages\n' "$PREFIX"
  else
    HOME="${ROOT}/toolchain-home" MAMBA_ROOT_PREFIX="$MAMBA_ROOT" XDG_CACHE_HOME="${CACHE}" \
    MAMBA_NO_BANNER=1 TMPDIR="${CACHE}/tmp" "${BOOTSTRAP}/micromamba" \
      create --yes --prefix "$PREFIX" --channel "$CONDA_CHANNEL" --override-channels \
      "${CONDA_PACKAGES[@]}" || fail_with "micromamba create failed; the prefix ${PREFIX} is incomplete"
  fi
  if [ ! -x "${PREFIX}/bin/zip" ]; then
    HOME="${ROOT}/toolchain-home" MAMBA_ROOT_PREFIX="$MAMBA_ROOT" XDG_CACHE_HOME="${CACHE}" \
    MAMBA_NO_BANNER=1 TMPDIR="${CACHE}/tmp" "${BOOTSTRAP}/micromamba" \
      install --yes --prefix "$PREFIX" --channel "$CONDA_CHANNEL" --override-channels "zip=3.0" ||
      fail_with "zip, which vcpkg's bootstrap requires, is not in ${PREFIX}"
  fi
  if [ ! -x "${PREFIX}/bin/autoreconf" ]; then
    HOME="${ROOT}/toolchain-home" MAMBA_ROOT_PREFIX="$MAMBA_ROOT" XDG_CACHE_HOME="${CACHE}" \
    MAMBA_NO_BANNER=1 TMPDIR="${CACHE}/tmp" "${BOOTSTRAP}/micromamba" \
      install --yes --prefix "$PREFIX" --channel "$CONDA_CHANNEL" --override-channels \
      "${CONDA_AUTOTOOLS[@]}" || fail_with "the autotools vcpkg needs are not in ${PREFIX}"
  fi

  say "LLVM ${CLANG_TIDY_VERSION}: the archive the release publishes, checked before it is unpacked"
  if [ -x "${LLVM}/bin/clang-tidy" ]; then
    printf '  [ok]   %s already holds the pinned analysis tools\n' "$LLVM"
  else
    download_verified "$LLVM_URL" "$LLVM_SHA256" "${BOOTSTRAP}/llvm.tar.xz"
    rm -rf "$LLVM"
    tar -xJf "${BOOTSTRAP}/llvm.tar.xz" -C "${BOOTSTRAP}" || fail_with "the LLVM archive does not unpack"
    mv "${BOOTSTRAP}/LLVM-${CLANG_TIDY_VERSION}-Linux-X64" "$LLVM"
    rm -f "${BOOTSTRAP}/llvm.tar.xz"
  fi

  say "bun ${BUN_VERSION}: the official release, checked before it is unpacked"
  if [ -x "${BUN}/bun" ]; then
    printf '  [ok]   %s already holds the pinned runtime\n' "$BUN"
  else
    download_verified "$BUN_URL" "$BUN_SHA256" "${BOOTSTRAP}/bun.zip"
    mkdir -p "${ROOT}/bun"
    unzip -q -o "${BOOTSTRAP}/bun.zip" -d "${ROOT}/bun" || fail_with "the bun archive does not unpack"
    chmod 0755 "${BUN}/bun"
    rm -f "${BOOTSTRAP}/bun.zip"
  fi

  say "the names on PATH, each a wrapper over the real binary"
  write_wrapper "g++" "$(conda_compiler "++")"
  write_wrapper "gcc" "$(conda_compiler "cc")"
  write_wrapper "cc" "$(conda_compiler "cc")"
  write_wrapper "c++" "$(conda_compiler "++")"
  write_wrapper "cmake" "${PREFIX}/bin/cmake"
  write_wrapper "clang" "${LLVM}/bin/clang"
  write_wrapper "clang-tidy" "${LLVM}/bin/clang-tidy"
  write_wrapper "bun" "${BUN}/bun"
  write_wrapper "zip" "${PREFIX}/bin/zip"

  say "the package registry: vcpkg at baseline ${VCPKG_BASELINE}"
  if [ ! -d "${VCPKG}/.git" ]; then
    git init --quiet "$VCPKG" || fail_with "cannot create ${VCPKG}"
    git -C "$VCPKG" remote add origin https://github.com/microsoft/vcpkg 2>/dev/null || true
  fi
  if ! git -C "$VCPKG" rev-parse --verify -q HEAD 2>/dev/null | grep -q "$VCPKG_BASELINE"; then
    git -C "$VCPKG" fetch --quiet --depth 1 origin "$VCPKG_BASELINE" ||
      fail_with "cannot fetch the vcpkg baseline $VCPKG_BASELINE"
    git -C "$VCPKG" checkout --quiet FETCH_HEAD || fail_with "cannot check out the vcpkg baseline"
  fi
  if [ ! -x "${VCPKG}/vcpkg" ]; then
    PATH="${PREFIX}/bin:${PATH}" "$VCPKG/bootstrap-vcpkg.sh" -disableMetrics ||
      fail_with "vcpkg did not bootstrap; it needs the zip on ${PREFIX}/bin"
  fi

  say "the checkout is built where the clear can remove it: ${SOURCE}"
  printf '  sync it with: rsync -a --exclude build --exclude .git %s/ %s/\n' "<checkout>" "$SOURCE"

  PATH="${BIN}:${PREFIX}/bin:${PATH}"
  check_path_and_versions
  [ "$findings" -eq 0 ] || fail_with "$findings fact(s) above did not hold"
  say "provisioned; the environment for one invocation is"
  print_environment
}

clear_all() {
  [ -d "$ROOT" ] || fail_with "there is no ${ROOT} to clear"
  [ -f "${BASELINE}/home.entries" ] ||
    fail_with "${BASELINE}/home.entries is missing, so the clear cannot prove what was left behind"
  local home_before cache_before startup_before host_before started
  home_before="$(tr '\n' ' ' <"${BASELINE}/home.entries")"
  cache_before="$(tr '\n' ' ' <"${BASELINE}/cache.entries")"
  startup_before="$(cat "${BASELINE}/startup.sha")"
  host_before="$(cat "${BASELINE}/host-compiler.txt")"
  started="$(cat "${BASELINE}/started.txt")"

  say "the host compiler, unchanged: ${HOST_COMPILER}"
  printf '  before (recorded %s): %s\n' "$started" "$host_before"
  printf '  after:  %s\n' "$(version_of "$HOST_COMPILER" --version)"

  say "removing ${ROOT}"
  # The clear runs from inside the directory it removes, so its own shell names that path and would
  # otherwise be reported as the process holding it.
  local held
  held="$(holders)"
  [ -z "$held" ] || fail_with "a process still holds ${ROOT}: ${held}"
  rm -rf "$ROOT" || fail_with "cannot remove ${ROOT}"

  say "nothing of ours remains"
  local home_after cache_after
  home_after="$(home_entries | tr '\n' ' ')"
  print_difference "the home directory" "$home_before" "$home_after"
  assert_that "the home directory holds the same entries as before the provision" \
    "$([ "$home_after" = "$home_before" ] && echo 1 || echo 0)" "${home_after}"
  if [ -d "${HOME}/.cache" ]; then
    cache_after="$( (cd "${HOME}/.cache" && ls -A) | tr '\n' ' ')"
  else
    cache_after="absent"
  fi
  print_difference "the cache directory" "$cache_before" "$cache_after"
  assert_that "the cache directory holds the same entries as before the provision" \
    "$([ "$cache_after" = "$cache_before" ] && echo 1 || echo 0)" "${cache_after}"
  local changed="" digest path
  while read -r digest path; do
    [ -n "$digest" ] || continue
    if [ ! -f "$path" ]; then
      changed="${changed} ${path}(gone)"
    elif [ "$(sha256sum "$path")" != "${digest}  ${path}" ]; then
      changed="${changed} ${path}"
    fi
  done <<<"$startup_before"
  assert_that "no shell startup file changed" "$([ -z "$changed" ] && echo 1 || echo 0)" \
    "${changed:-unchanged}"
  # The account runs its own jobs, so only the directories a package manager or a shell could touch are
  # searched: anything a compiler packager writes lands in one of them, and a chemistry job does not.
  local new_paths="" dir found
  for dir in "${WATCHED_DIRS[@]}"; do
    [ -d "${HOME}/${dir}" ] || continue
    found="$(find "${HOME}/${dir}" -xdev -newermt "$started" -not -path "${ROOT}/*" 2>/dev/null)"
    [ -z "$found" ] || new_paths="${new_paths}${found} "
  done
  assert_that "no file outside ${ROOT} was written under the directories a package manager uses" \
    "$([ -z "$new_paths" ] && echo 1 || echo 0)" "${new_paths:-nothing newer than the start}"
  local still_running
  still_running="$(holders)"
  assert_that "no process of ours is left" "$([ -z "$still_running" ] && echo 1 || echo 0)" "${still_running:-nothing}"
  assert_that "the host compiler still reports the version it reported before" \
    "$([ "$(version_of "$HOST_COMPILER" --version)" = "$host_before" ] && echo 1 || echo 0)" \
    "$(version_of "$HOST_COMPILER" --version)"

  [ "$findings" -eq 0 ] || fail_with "$findings fact(s) above did not hold; inspect the report"
  say "cleared: ${ROOT} is gone and the home directory stands as it did before"
}

case "${1:-check}" in
  provision) provision ;;
  check) check_path_and_versions; [ "$findings" -eq 0 ] || fail_with "$findings fact(s) above did not hold; run 'provision' or fix what is named" ;;
  clear) clear_all ;;
  env) print_environment ;;
  *)
    fail_with "unknown command '$1': expected provision, check, clear or env"
    ;;
esac
