#!/usr/bin/env bash
# Build and install the source-pinned dependencies the service images and the C++ CI lanes link:
# trantor 1.5.28, drogon 1.9.14 (ORM + PostgreSQL, patched), tree-sitter 0.26.9, tree-sitter-c 0.24.1,
# simdjson 5.1.0, sqlpp23 0.70, aws-sdk-cpp 1.11.900 (s3), Catch2 3.16.1 and inja 3.5.0.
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
SIMDJSON_VERSION=5.1.0
SIMDJSON_SHA512=e166657fdb4a80796ff7991c298aeaab0296dc2a4f8bf3a95a8bde2dbf0eda9cf5e967a6d3bfd140fde4458ba8bf2690dd089edefa82b9033b1da325a1173915
SQLPP23_VERSION=0.70
SQLPP23_SHA512=1e2229a39f5fabcaa597c3d6a86d6457703c3e69309b93dc7cba4e3bad7540d23be3c1a225205dec0ab526cfbc8bf7e819ce1dbebf123bfaa78dbae85f060ab8
CATCH2_VERSION=3.16.1
CATCH2_SHA512=a6b0f1d1bd9178382f06de9773b31e3efdcdfb20fc3b65b23d9675e0838da6f64c417a75e062bda918dd28781e5d11a78e7130cef2394e676c7bc2da9e49106b
INJA_VERSION=3.5.0
INJA_SHA512=3b8924f22ae62d58f03ae16b9c485ee35c617aa37d99d94b0ab21e8fd70fa51ef3a10de6f578b51fa3e1dcf37afe484c409c9abb5c6525b5b49a3bafc46c47c7
AWSSDK_VERSION=1.11.900
AWSSDK_COMMIT=51167b10e1e8818efb5fd57be6f8ce09e4bcd79d

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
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
fetch "https://github.com/simdjson/simdjson/archive/v${SIMDJSON_VERSION}.tar.gz" "$work/simdjson.tar.gz" "$SIMDJSON_SHA512"
fetch "https://github.com/rbock/sqlpp23/archive/${SQLPP23_VERSION}.tar.gz" "$work/sqlpp23.tar.gz" "$SQLPP23_SHA512"
fetch "https://github.com/catchorg/Catch2/archive/refs/tags/v${CATCH2_VERSION}.tar.gz" "$work/catch2.tar.gz" "$CATCH2_SHA512"
fetch "https://github.com/pantor/inja/archive/refs/tags/v${INJA_VERSION}.tar.gz" "$work/inja.tar.gz" "$INJA_SHA512"

mkdir -p "$work/trantor" "$work/drogon" "$work/tree-sitter" "$work/tree-sitter-c" \
  "$work/simdjson" "$work/sqlpp23" "$work/catch2" "$work/inja"
tar -xzf "$work/trantor.tar.gz" -C "$work/trantor" --strip-components=1
tar -xzf "$work/drogon.tar.gz" -C "$work/drogon" --strip-components=1
tar -xzf "$work/tree-sitter.tar.gz" -C "$work/tree-sitter" --strip-components=1
tar -xzf "$work/tree-sitter-c.tar.gz" -C "$work/tree-sitter-c" --strip-components=1
tar -xzf "$work/simdjson.tar.gz" -C "$work/simdjson" --strip-components=1
tar -xzf "$work/sqlpp23.tar.gz" -C "$work/sqlpp23" --strip-components=1
tar -xzf "$work/catch2.tar.gz" -C "$work/catch2" --strip-components=1
tar -xzf "$work/inja.tar.gz" -C "$work/inja" --strip-components=1

cmake -S "$work/trantor" -B "$work/trantor/build" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF -DCMAKE_CXX_FLAGS="-Wno-error=deprecated-declarations" \
  -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null
cmake --build "$work/trantor/build" -j"$(nproc)" >/dev/null
cmake --install "$work/trantor/build" >/dev/null
install_license trantor "$work/trantor/License"

patch -d "$work/drogon" -p1 < "${root}/vcpkg-ports/drogon/0001-vcpkg.patch"
patch -d "$work/drogon" -p1 < "${root}/vcpkg-ports/drogon/0002-drogon-config.patch"
patch -d "$work/drogon" -p1 < "${root}/vcpkg-ports/drogon/0004-db-client-teardown.patch"
cmake -S "$work/drogon" -B "$work/drogon/build" -DCMAKE_BUILD_TYPE=Release \
  -DUSE_SUBMODULE=OFF -DBUILD_SHARED_LIBS=OFF -DBUILD_CTL=OFF -DBUILD_EXAMPLES=OFF \
  -DBUILD_TESTING=OFF -DBUILD_ORM=ON -DBUILD_POSTGRESQL=ON -DBUILD_MYSQL=OFF \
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

cmake -S "$work/simdjson" -B "$work/simdjson/build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$prefix" \
  -DBUILD_SHARED_LIBS=OFF -DSIMDJSON_DEVELOPER_MODE=OFF \
  -DSIMDJSON_SANITIZE_UNDEFINED=OFF -DSIMDJSON_SANITIZE=OFF \
  -DSIMDJSON_SANITIZE_THREADS=OFF -DSIMDJSON_DEVELOPMENT_CHECKS=OFF \
  -DSIMDJSON_VERBOSE_LOGGING=OFF -DSIMDJSON_EXCEPTIONS=OFF \
  -DSIMDJSON_ENABLE_THREADS=OFF -DSIMDJSON_DISABLE_DEPRECATED_API=ON \
  -DSIMDJSON_SKIPUTF8VALIDATION=OFF >/dev/null
cmake --build "$work/simdjson/build" -j"$(nproc)" >/dev/null
cmake --install "$work/simdjson/build" >/dev/null
install_license simdjson "$work/simdjson/LICENSE"

cmake -S "$work/sqlpp23" -B "$work/sqlpp23/build" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null
cmake --install "$work/sqlpp23/build" >/dev/null
install_license sqlpp23 "$work/sqlpp23/LICENSE"

cmake -S "$work/catch2" -B "$work/catch2/build" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DCATCH_BUILD_TESTING=OFF -DCATCH_INSTALL_DOCS=OFF \
  -DCATCH_INSTALL_EXTRAS=ON -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null
cmake --build "$work/catch2/build" -j"$(nproc)" >/dev/null
cmake --install "$work/catch2/build" >/dev/null
install_license catch2 "$work/catch2/LICENSE.txt"

cmake -S "$work/inja" -B "$work/inja/build" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DINJA_BUILD_TESTS=OFF -DINJA_EXPORT=OFF \
  -DINJA_USE_EMBEDDED_JSON=ON -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null
cmake --install "$work/inja/build" >/dev/null
install_license inja "$work/inja/LICENSE"

git clone --depth 1 --branch "${AWSSDK_VERSION}" --recurse-submodules --shallow-submodules \
  https://github.com/aws/aws-sdk-cpp.git "$work/aws-sdk-cpp" >/dev/null 2>&1
test "$(git -C "$work/aws-sdk-cpp" rev-parse HEAD)" = "$AWSSDK_COMMIT"
cmake -S "$work/aws-sdk-cpp" -B "$work/aws-sdk-cpp/build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$prefix" -DBUILD_SHARED_LIBS=OFF -DBUILD_ONLY=s3 \
  -DBUILD_DEPS=ON -DENABLE_TESTING=OFF -DENABLE_UNITY_BUILD=ON \
  -DENABLE_OPENSSL_ENCRYPTION=ON -DAWS_SDK_WARNINGS_ARE_ERRORS=OFF >/dev/null
cmake --build "$work/aws-sdk-cpp/build" -j"$(nproc)" >/dev/null
cmake --install "$work/aws-sdk-cpp/build" >/dev/null
sed -i '/^include(CMakeFindDependencyMacro)$/a find_dependency(ZLIB)\nfind_dependency(CURL)' \
  "${prefix}/lib/cmake/aws-cpp-sdk-core/aws-cpp-sdk-core-config.cmake"
install_license aws-sdk-cpp "$work/aws-sdk-cpp/LICENSE"

printf 'installed trantor %s, drogon %s, tree-sitter %s, tree-sitter-c %s, simdjson %s, sqlpp23 %s, catch2 %s, inja %s, aws-sdk-cpp %s into %s\n' \
  "$TRANTOR_VERSION" "$DROGON_VERSION" "$TREE_SITTER_VERSION" "$TREE_SITTER_C_VERSION" \
  "$SIMDJSON_VERSION" "$SQLPP23_VERSION" "$CATCH2_VERSION" "$INJA_VERSION" "$AWSSDK_VERSION" "$prefix"
