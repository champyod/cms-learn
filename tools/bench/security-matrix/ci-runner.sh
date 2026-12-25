#!/usr/bin/env bash
# Runs the five-language nsjail + Kafel security matrix on a GitHub-hosted runner.
#
# The hosted runner has no nsjail, no delegated cgroup v2 hierarchy and no user namespaces for the job,
# so the live cells cannot run natively there. This script builds the pinned runner image (the GCC 16.2.0
# base by digest from deploy/runner/Dockerfile, the five toolchains, nsjail 3.4 at its commit-pinned
# source, and bun 1.3.14) and runs tools/bench/security-matrix/run.sh inside an ephemeral privileged
# container whose cgroup namespace is the host's. nsjail then creates its transient NSJAIL.<pid> cgroups
# in the runner's cgroup hierarchy and removes them after each cell.
#
# The static contract runs inside the container too. Exit 77 (BLOCKED) is passed through unchanged so the
# job can print its explicit ::error:: and fail; a missing prerequisite is never greenwashed into a pass.
set -euo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
image="${CMS_SECURITY_MATRIX_IMAGE:-cms-security-matrix:nsjail34}"
build_dir="$(mktemp -d)"
cleanup() { rm -rf "$build_dir"; }
trap cleanup EXIT

cat > "$build_dir/Dockerfile" <<'DOCKERFILE'
FROM gcc@sha256:07280eb2e744f1b7a2d8d4a3894c089ea07266c109758afc388a634bd098e4eb

ENV DEBIAN_FRONTEND=noninteractive

# The five toolchains and nsjail's build inputs; the base already carries GCC/G++ 16.2.0.
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        ca-certificates curl git make pkg-config bison flex unzip \
        python3 openjdk-21-jdk-headless rustc cargo \
        libnl-3-dev libnl-genl-3-dev libnl-route-3-dev protobuf-compiler libprotobuf-dev \
    && rm -rf /var/lib/apt/lists/*

# nsjail 3.4 at the tag commit, with its bundled Kafel at the submodule commit, verified before the build.
RUN git clone --depth 1 --branch 3.4 --recurse-submodules https://github.com/google/nsjail.git /usr/src/nsjail \
    && cd /usr/src/nsjail \
    && test "$(git rev-parse HEAD)" = "079d70dda4aa1edd9512cfd25ff1e47e316dc355" \
    && test "$(git -C kafel rev-parse HEAD)" = "1af0975af45ca4404f357b9a4e1636f53a01bfd3" \
    && make -j"$(nproc)" \
    && install -m 0755 nsjail /usr/local/bin/nsjail \
    && ldd /usr/local/bin/nsjail

# bun runs check.ts and live.ts inside the container; the version and release digest match deploy/runner.
ARG BUN_VERSION=1.3.14
ARG BUN_SHA256=951ee2aee855f08595aeec6225226a298d3fea83a3dcd6465c09cbccdf7e848f
RUN curl -fsSL "https://github.com/oven-sh/bun/releases/download/bun-v${BUN_VERSION}/bun-linux-x64.zip" -o /tmp/bun.zip \
    && echo "${BUN_SHA256}  /tmp/bun.zip" | sha256sum -c - \
    && unzip -q /tmp/bun.zip -d /opt \
    && ln -sf /opt/bun-linux-x64/bun /usr/local/bin/bun \
    && rm -f /tmp/bun.zip \
    && bun --version

# live.ts writes each cell under $XDG_CACHE_HOME/cms-learn/security-matrix. Keeping it under /tmp makes
# the cell directory reachable by the uid nsjail maps into the jail when it bind-mounts /work.
ENV XDG_CACHE_HOME=/tmp/cms-security-matrix-cache
RUN mkdir -p /tmp/cms-security-matrix-cache

# The image answers with the versions the matrix runs; a rebuild that lost one fails here.
RUN nsjail --help | head -1 && gcc --version | head -1 && g++ --version | head -1 \
    && python3 --version && javac -version && java -version \
    && rustc --version && bun --version
DOCKERFILE

echo "security-matrix: building runner image ${image} from tools/bench/security-matrix/ci-runner.sh"
docker build --tag "$image" "$build_dir"

set +e
docker run --rm --privileged --cgroupns=host \
  --volume "$root:/src" \
  --workdir /src \
  "$image" \
  bash tools/bench/security-matrix/run.sh
rc=$?
set -e
exit "$rc"
