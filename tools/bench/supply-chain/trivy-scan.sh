#!/usr/bin/env bash
# Trivy CVE, secret and configuration scan with the pinned scanner and the config in trivy.yaml.
#
# Usage:
#   bash tools/bench/supply-chain/trivy-scan.sh [--target DIR] [--output FILE] [--sbom-out DIR]
#
# Pass 1 scans the target tree for fixable HIGH/CRITICAL CVEs and secrets. Pass 2 scans <target>/deploy for
# configuration hardening at MEDIUM+ (the same scope as tools/security-scan.sh, so untouched legacy
# Dockerfiles outside the deployment contract do not turn the gate red).
#
# Modes, chosen by what the host carries: a pinned `trivy` binary on PATH (TRIVY_BIN overrides), else the
# pinned `aquasec/trivy:0.66.0` image through docker. Without either, exit 77 with the exact prerequisite:
# no scan ran and nothing passed.
#
# Exit: 0 clean, 1 finding, 77 scanner unavailable or unable to produce a verdict, 2 usage.
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
target="$root"
output=""
sbom_out=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    --target) target="${2:?--target needs a directory}"; shift 2 ;;
    --output) output="${2:?--output needs a file}"; shift 2 ;;
    --sbom-out) sbom_out="${2:?--sbom-out needs a directory}"; shift 2 ;;
    *) echo "trivy-scan: unknown argument $1" >&2; exit 2 ;;
  esac
done

config="$dir/trivy.yaml"
[ -f "$config" ] || { echo "trivy scan FAILED: no trivy.yaml beside the wrapper" >&2; exit 2; }
[ -d "$target" ] || { echo "trivy scan FAILED: target $target is not a directory" >&2; exit 2; }
target="$(cd "$target" && pwd)"
if [ -n "$output" ]; then
  mkdir -p "$(dirname "$output")"
  output="$(cd "$(dirname "$output")" && pwd)/$(basename "$output")"
fi
if [ -n "$sbom_out" ]; then
  mkdir -p "$sbom_out"
  sbom_out="$(cd "$sbom_out" && pwd)"
fi

trivy_bin="${TRIVY_BIN:-$(command -v trivy 2>/dev/null || true)}"
trivy_image="${TRIVY_IMAGE:-aquasec/trivy:0.66.0@sha256:086971aaf400beebd94e8300fd8ea623774419597169156cec56eec5b00dfb1e}"
trivy_cache="${TRIVY_CACHE_VOLUME:-cms-learn-trivy-cache}"
mode=""
if [ -n "$trivy_bin" ] && [ -x "$trivy_bin" ]; then
  mode="binary"
  reported="$("$trivy_bin" --version 2>/dev/null | sed -n 's/.*Version: *\([0-9][0-9.]*\).*/\1/p' | head -1)"
  if [ "$reported" != "0.66.0" ]; then
    echo "trivy scan blocked: trivy at $trivy_bin reports ${reported:-unknown}; pins.json requires 0.66.0" >&2
    exit 77
  fi
elif command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
  if ! docker image inspect "$trivy_image" >/dev/null 2>&1; then
    docker pull -q "$trivy_image" >/dev/null 2>&1 || true
  fi
  if docker image inspect "$trivy_image" >/dev/null 2>&1; then
    mode="docker"
  fi
fi
if [ -z "$mode" ]; then
  echo "trivy scan blocked: needs a trivy binary reporting 0.66.0 on PATH (TRIVY_BIN) or the pinned image ${trivy_image} (docker pull failed); no scan ran"
  exit 77
fi

tmp="$(mktemp)"
trap 'rm -f "$tmp"' EXIT

classify() {  # label, status
  local label="$1" status="$2"
  [ "$status" -eq 0 ] && return 0
  if grep -qE 'FATAL|failed to download|failed to load|context deadline exceeded|no such image' "$tmp"; then
    echo "trivy scan blocked: $label could not run — the scanner produced no verdict" >&2
    return 77
  fi
  echo "trivy scan FAILED: $label reported a finding" >&2
  return 1
}

docker_scan() {  # host-dir, trivy subcommand, extra args
  local host_dir="$1" subcommand="$2"
  shift 2
  docker run --rm -v "${host_dir}:/src:ro" -v "$trivy_cache:/root/.cache/trivy" \
    -v "$dir/trivy.yaml:/etc/trivy/trivy.yaml:ro" \
    "$trivy_image" "$subcommand" --config /etc/trivy/trivy.yaml "$@" /src >"$tmp" 2>&1
}

output_args=()
if [ -n "$output" ] && [ "$mode" = "binary" ]; then
  output_args=(--output "$output")
fi
if [ "$mode" = "binary" ]; then
  "$trivy_bin" fs --config "$config" --scanners vuln,secret --severity HIGH,CRITICAL --exit-code 1 \
    "${output_args[@]+"${output_args[@]}"}" "$target" >"$tmp" 2>&1
else
  docker_scan "$target" fs --scanners vuln,secret --severity HIGH,CRITICAL --exit-code 1
fi
status=$?
cat "$tmp"
if [ -n "$output" ] && [ "$mode" != "binary" ]; then
  cp "$tmp" "$output"
fi
classify "the vulnerability and secret scan" "$status" || exit $?

if [ -d "$target/deploy" ]; then
  if [ "$mode" = "binary" ]; then
    "$trivy_bin" config --config "$config" --severity MEDIUM,HIGH,CRITICAL \
      --exit-code 1 "$target/deploy" >"$tmp" 2>&1
  else
    docker_scan "$target/deploy" config --severity MEDIUM,HIGH,CRITICAL --exit-code 1
  fi
  status=$?
  cat "$tmp"
  classify "the deployment configuration scan" "$status" || exit $?
else
  echo "trivy-scan: no deploy/ directory under the target; deployment configuration scan skipped"
fi

if [ -n "$sbom_out" ]; then
  for format in cyclonedx spdx-json; do
    file="$sbom_out/trivy-fs-$format.json"
    if [ "$mode" = "binary" ]; then
      "$trivy_bin" fs --config "$config" --exit-code 0 --format "$format" --output "$file" "$target" >"$tmp" 2>&1
    else
      docker run --rm -v "$target:/src:ro" -v "$sbom_out:/out" -v "$trivy_cache:/root/.cache/trivy" \
        -v "$dir/trivy.yaml:/etc/trivy/trivy.yaml:ro" \
        "$trivy_image" fs --config /etc/trivy/trivy.yaml --exit-code 0 --format "$format" \
        --output "/out/${file##*/}" /src >"$tmp" 2>&1
    fi
    status=$?
    classify "SBOM generation ($format)" "$status" || exit $?
    echo "trivy-scan: wrote ${file##*/}"
  done
fi

echo "trivy-scan: clean"
