#!/usr/bin/env bash
# Build and install the source-pinned dependencies the service image ships and the C++ CI lanes link:
# trantor 1.5.28, drogon 1.9.14, tree-sitter 0.26.9, tree-sitter-c 0.24.1.
# Every tarball is verified with SHA-512; the sums match deploy/services/Dockerfile and
# tools/bench/supply-chain/pins.json. Usage: install-source-deps.sh [prefix] (default /usr/local).
set -euo pipefail

TRANTOR_VERSION=1.5.28
TRANTOR_SHA512=12944d5acf2d4e9b1106319080f31515aa46ba6eed4339d960bc79b10576cf4ff5d86e70687632f1efe4ccf1f4f6b6049ca181df8532428f66f2a1071f3412d5
DROGON_VERSION=1.9.14
DROGON_SHA512=19108dc00cfe0ca46eb45e1c47808ba742f41626407ced322202c417a1ce159e787fbe54c435c6543790df6ee97447875555d4a81cfcfd55bb82a2778e57cf4b
TREE_SITTER_VERSION=0.26.9
TREE_SITTER_SHA512=65ba2302c418516518bef6bffdce0cec49eea00faf178e8aa57b18b6e6158efaf9841f34e7da087520333e2409c0d392ad4b71ff2b43e05a5f56dd5c64c07ec9
TREE_SITTER_C_VERSION=0.24.1
TREE_SITTER_C_SHA512=51cf052230ee835d4ae5e6c5adb24aeaeba3b4f106aceefaf4000bd0e57321946f1b3e3b0f9ea71d1c17a618604c6c7269c80c3ecc5ca17e22c883ff5ce4c304

prefix="${1:-/usr/local}"
work="$(mktemp -d)"
cleanup() { rm -rf "$work"; }
trap cleanup EXIT

fetch() {
  local url="$1" out="$2" sum="$3"
  curl -fsSL "$url" -o "$out"
  printf '%s  %s\n' "$sum" "$out" | sha512sum -c - >/dev/null
}

install_license() {
  local name="$1" file="$2"
  [ -f "$file" ] || return 0
  install -Dm0644 "$file" "${prefix}/share/doc/${name}/LICENSE"
}

fetch "https://github.com/an-tao/trantor/archive/v${TRANTOR_VERSION}.tar.gz" "$work/trantor.tar.gz" "$TRANTOR_SHA512"
fetch "https://github.com/drogonframework/drogon/archive/v${DROGON_VERSION}.tar.gz" "$work/drogon.tar.gz" "$DROGON_SHA512"
fetch "https://github.com/tree-sitter/tree-sitter/archive/v${TREE_SITTER_VERSION}.tar.gz" "$work/tree-sitter.tar.gz" "$TREE_SITTER_SHA512"
fetch "https://github.com/tree-sitter/tree-sitter-c/archive/v${TREE_SITTER_C_VERSION}.tar.gz" "$work/tree-sitter-c.tar.gz" "$TREE_SITTER_C_SHA512"

mkdir -p "$work/trantor" "$work/drogon" "$work/tree-sitter" "$work/tree-sitter-c"
tar -xzf "$work/trantor.tar.gz" -C "$work/trantor" --strip-components=1
tar -xzf "$work/drogon.tar.gz" -C "$work/drogon" --strip-components=1
tar -xzf "$work/tree-sitter.tar.gz" -C "$work/tree-sitter" --strip-components=1
tar -xzf "$work/tree-sitter-c.tar.gz" -C "$work/tree-sitter-c" --strip-components=1

cmake -S "$work/trantor" -B "$work/trantor/build" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null
cmake --build "$work/trantor/build" -j"$(nproc)" >/dev/null
cmake --install "$work/trantor/build" >/dev/null
install_license trantor "$work/trantor/License"

cmake -S "$work/drogon" -B "$work/drogon/build" -DCMAKE_BUILD_TYPE=Release \
  -DUSE_SUBMODULE=OFF -DBUILD_SHARED_LIBS=OFF -DBUILD_CTL=OFF -DBUILD_EXAMPLES=OFF \
  -DBUILD_TESTING=OFF -DBUILD_ORM=OFF -DBUILD_POSTGRESQL=OFF -DBUILD_MYSQL=OFF \
  -DBUILD_SQLITE=OFF -DBUILD_REDIS=OFF -DBUILD_YAML_CONFIG=OFF \
  -DCMAKE_PREFIX_PATH="$prefix" -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null
cmake --build "$work/drogon/build" -j"$(nproc)" >/dev/null
cmake --install "$work/drogon/build" >/dev/null
install_license drogon "$work/drogon/LICENSE"

cmake -S "$work/tree-sitter" -B "$work/tree-sitter/build" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null
cmake --build "$work/tree-sitter/build" -j"$(nproc)" >/dev/null
cmake --install "$work/tree-sitter/build" >/dev/null
install_license tree-sitter "$work/tree-sitter/LICENSE"

gcc -O2 -fPIC -I"$work/tree-sitter-c/src" -c "$work/tree-sitter-c/src/parser.c" -o "$work/tree-sitter-c.o"
install -d "${prefix}/lib" "${prefix}/include/tree_sitter"
ar rcs "${prefix}/lib/libtree-sitter-c.a" "$work/tree-sitter-c.o"
install -m0644 "$work/tree-sitter-c/bindings/c/tree_sitter/tree-sitter-c.h" \
  "${prefix}/include/tree_sitter/tree-sitter-c.h"
install_license tree-sitter-c "$work/tree-sitter-c/LICENSE"

printf 'installed trantor %s, drogon %s, tree-sitter %s, tree-sitter-c %s into %s\n' \
  "$TRANTOR_VERSION" "$DROGON_VERSION" "$TREE_SITTER_VERSION" "$TREE_SITTER_C_VERSION" "$prefix"
