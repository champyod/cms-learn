# Dependencies

Every package, image and tool the project uses, with the version it is pinned to and the licence it
carries. A dependency that is not in this table is not allowed in the build.

## C++ — pinned source builds (ADR 0092)

The unified CMake build links source-pinned dependencies built by
`tools/bench/supply-chain/install-source-deps.sh` and by `deploy/services/Dockerfile`. Every tarball is
verified by SHA-512; the digests are recorded in `tools/bench/supply-chain/pins.json` and appear
identically in both build paths.

| Package | Version | Licence | Used for |
|---|---|---|---|
| drogon | **1.9.14** (SHA-512-pinned tarball with `BUILD_ORM=ON`, `BUILD_POSTGRESQL=ON`, and the in-tree `vcpkg-ports/drogon/000{1,2,4}` patches) | MIT | HTTP server, routing, `orm::DbClient` Postgres pool, sessions |
| trantor | **1.5.28** (SHA-512-pinned tarball) | BSD-2-Clause | event loop under Drogon for the gateway HTTP stack |
| inja | **3.5.0** (SHA-512-pinned tarball, `INJA_USE_EMBEDDED_JSON=ON`) | MIT | template engine linked by the C++ targets |
| simdjson | **5.1.0** (SHA-512-pinned tarball, exceptions off) | Apache-2.0 | JSON parsing in the generator and service images |
| tree-sitter | **0.26.9** (SHA-512-pinned tarball) | MIT | incremental AST parsing for the classroom similarity engine |
| tree-sitter-c | **0.24.1** (SHA-512-pinned tarball) | MIT | C grammar linked by the classroom similarity engine |
| nsjail | **3.4** (commit `079d70dda4aa1edd9512cfd25ff1e47e316dc355`, built from the SHA-512-pinned tarball in `deploy/services/Dockerfile` into `/usr/sbin/nsjail` in the judge and generator images) | Apache-2.0 | judge compile, run, checker, and interactor sandbox |
| Kafel | bundled with nsjail **3.4** (commit `1af0975af45ca4404f357b9a4e1636f53a01bfd3`, linked into nsjail from a SHA-512-pinned tarball) | Apache-2.0 | seccomp-BPF allowlists for judge sandbox profiles |
| sqlpp23 | **0.70** (SHA-512-pinned tarball, header-only) | BSD-2-Clause | compile-time-checked SQL; executed through the connector in `db/` |
| catch2 | **3.16.1** (SHA-512-pinned tarball, extras installed) | BSL-1.0 | core, db, api, legacy bank, legacy judge and generator tests |
| aws-sdk-cpp | **1.11.900** (tag `1.11.900`, commit `51167b10e1e8818efb5fd57be6f8ce09e4bcd79d`, `BUILD_DEPS=ON`, s3 only, static) | Apache-2.0 | the one object-store client in `core/src/object_store.cpp`: `GetObject` to read, `PutObject` to write; nothing else in the tree speaks S3 |
| libsodium | Debian trixie `libsodium-dev` 1.0.18-1+deb13u1 | ISC | envelope encryption for sealed secrets, SHA-256 source digests, signature checks in services |
| spdlog | Debian trixie `libspdlog-dev` 1:1.15.2+ds-2 | MIT | structured logging in the service executables |
| openssl | Debian trixie `libssl-dev` 3.5.10-1~deb13u1 | Apache-2.0 | TLS under `curl`, `libpq`, `trantor` (Drogon), `aws-c-cal`, `s2n` and `aws-sdk-cpp` |

The `vcpkg-ports/drogon` directory now carries patches only, not a vcpkg manifest; the installer applies
`0001-vcpkg.patch`, `0002-drogon-config.patch`, and `0004-db-client-teardown.patch` to the drogon
tarball. The last patch fixes drogon issue #2552: the last `DbClient` reference released inside a
DbLoop callback destroyed the loop pool on that same thread and `EventLoopThread`'s destructor joined
itself (`Resource deadlock avoided`), so the pool is held in a `unique_ptr` and torn down on a helper
thread in that case.

### Debian build dependencies — service image and CI lanes

The service image (`deploy/services/Dockerfile`) and both C++ CI lanes install these distribution
packages (Debian trixie). CI's `BUILD_TOOLS` list carries the same package names; the pinned versions
are the trixie package versions recorded here and in `tools/bench/supply-chain/pins.json`.

| Package | Version | Licence | Used for |
|---|---|---|---|
| grpc | 1.51.1-6 (libgrpc++-dev) | Apache-2.0 | gRPC C++ runtime and `grpc_cpp_plugin` for the proto/cms/v1 generated stubs and the five service executables |
| protobuf | 3.21.12-11+deb13u1 (libprotobuf-dev, protobuf-compiler) | BSD-3-Clause | protobuf runtime, `protoc` and generated message code |
| cmake | 3.31.6-2 | BSD-3-Clause | configure and build of the service image and CI lanes |
| libcurl4-openssl-dev | 8.14.1-2+deb13u7 | curl | OIDC HTTPS code exchange in auth; source tarball download in the image build |
| libjsoncpp-dev | 1.9.6-3 | MIT | JSON parser under Drogon in the gateway |
| libspdlog-dev | 1:1.15.2+ds-2 | MIT | structured logging in the service executables |
| libbrotli-dev | 1.1.0-2+deb13u1 | MIT | HTTP compression in Drogon |
| libc-ares-dev | 1.34.9-1~deb13u1 | MIT | asynchronous DNS in Trantor and Drogon |
| uuid-dev (libuuid) | 2.41.5-0+deb13u1 | BSD-3-Clause | UUID generation in Drogon and Trantor |
| zlib1g-dev | 1:1.3.dfsg+really1.3.1-1+deb13u1 | Zlib | gzip and HTTP compression in Drogon and libcurl |
| libsodium-dev | 1.0.18-1+deb13u1 | ISC | envelope encryption in auth and control, HMAC/SHA-256 and Ed25519 in submission |
| libpq-dev | 17.12-0+deb13u1 | PostgreSQL | libpq client used by `db/` and the database-backed services |
| libzstd-dev | 1.5.7+dfsg-1+deb13u1 | BSD-3-Clause | zstd symbols required by the static `libcrypto.a` linked through the AWS SDK |
| python3 | 3.13.5-1 | PSF-2.0 | `python3_cpython` judge language runtime (and generator sandbox) |
| pypy3 | 7.3.19+dfsg-2 (PyPy 7.3.19, Python 3.11.11) | MIT | `python3_pypy` judge language runtime |
| openjdk-21-jdk-headless | 21.0.13.1+2-1~deb13u1 | GPL-2.0-only WITH Classpath-exception-2.0 | `java_lts` judge `javac`/`java` runtime (21.0.13.1) |
| rustc | 1.85.1+dfsg1-1+deb13u1 | MIT OR Apache-2.0 | `rust` judge compiler |

Trantor 1.5.28 and Drogon 1.9.14 are built from SHA-512-pinned tarballs in the image (the
distribution Drogon 1.9.0 predates the SSE stream API the gateway uses); Drogon is built with
`BUILD_ORM=ON` and `BUILD_POSTGRESQL=ON` and the in-tree `vcpkg-ports/drogon/000{1,2,4}` patches so
the generator image can use its PostgreSQL pool. The judge/generator image also installs `bison`,
`flex`, and `libnl-route-3-dev` as build inputs for nsjail 3.4. The LICENSE files of the source-built
dependencies (trantor, drogon, tree-sitter, tree-sitter-c, catch2, inja, simdjson, sqlpp23,
aws-sdk-cpp, nsjail and kafel) are installed under `/usr/local/share/doc/<name>/LICENSE` in the
service image. CI builds all of them from the pinned tarballs and AWS tag through
`tools/bench/supply-chain/install-source-deps.sh`, the same script a development host runs.

### OpenSSL 4.x is deliberately not taken

OpenSSL 4.1.0 exists upstream and this project stays on the Debian trixie 3.5 line (3.5.10). That was measured, not assumed: a probe
built 4.1.0 from source, and while the library itself compiles, `s2n` 1.7.6 does not — it dereferences
`ASN1_IA5STRING`, which 4.x made opaque, and calls `ASN1_STRING_data`, which 4.x removed. `aws-c-io`,
`aws-crt-cpp` and `aws-sdk-cpp` all sit on `s2n`, so the S3 path is the first casualty. Adopting 4.1
today would mean owning patches to a TLS library in the security path. The trigger to revisit is s2n
shipping 4.x support; the five port-recipe changes 4.1 needs are already known and small.

### How the packages arrive

The presets are the unified matrix `safety`, `release`, and `tidy`; there is no toolchain file and no
manifest resolver. CMake finds the source-built packages through the standard prefix (`/usr/local`) or
`CMAKE_PREFIX_PATH`. The service image builds them in `deps-base`/`deps-generator`; a development host
and CI install them once with:

```bash
export CMAKE_PREFIX_PATH="$HOME/.cms-learn/deps"   # or install into /usr/local
bash tools/bench/supply-chain/install-source-deps.sh "$HOME/.cms-learn/deps"
```

All targets are configured together: `core`, `db`, `services/*`, `generator`, `cmsctl`, and `references`.
`CMakeUserPresets.json` may hold a machine-specific `CMAKE_PREFIX_PATH` and is not committed.

### Preparing a development host

The host needs GCC 16 or newer, CMake, pkg-config, gRPC/protobuf development packages, libpq, libsodium,
spdlog, jsoncpp, libcurl, brotli, c-ares, uuid, zlib and OpenSSL development headers (the Debian
packages in the table above; Arch equivalents via pacman), plus `git`, `curl`, `patch` and `tar` to run
the installer. Build the source dependencies once into a prefix you can write:

```bash
bash tools/bench/supply-chain/install-source-deps.sh "$HOME/.cms-learn/deps"
export CMAKE_PREFIX_PATH="$HOME/.cms-learn/deps"
cmake --preset safety && cmake --build --preset safety
```

Nothing here runs in production: the server has containers only, and the build images carry their own
toolchain.

### Caches, and how to clear them

The installer builds in a temporary directory and installs into the prefix; nothing is cached inside the
repository except the build trees:

| What | Where | Cleared by |
|---|---|---|
| installed source dependencies | the prefix (`/usr/local` or `$CMAKE_PREFIX_PATH`) | delete the prefix and re-run `install-source-deps.sh` |
| CMake build trees | `build/{safety,release,tidy}` | `rm -rf build` |

Both are disposable; the SHA-512 pins in `tools/bench/supply-chain/pins.json` and the installer decide
versions, not the cache.

### Build tools the installer needs

Beyond the compiler and `cmake`, the source-dependency build needs:

| Tool | What needs it |
|---|---|
| `make` or `ninja` | the source-dependency CMake projects |
| `pkg-config` | dependency discovery for the system libraries |
| `patch` | the three drogon patches applied to the tarball |
| `perl` | CMake/OpenSSL helper scripts |
| `git`, `curl`, `ca-certificates`, `tar`, `gzip` | fetching and unpacking the pinned sources and the AWS SDK tag |
| `python3`, `bison`, `flex`, `autoconf`, `automake`, `libtool` | helper build steps of the service image and CI lanes |

These are OS packages, not the libraries the project links. The list is kept in one place in CI: the
workflow's `BUILD_TOOLS` environment variable, installed by both C++ lanes (`cpp-fast` and `cpp-full`).

## Rust — retired

The Rust `Cargo.toml` / Rust `cmsctl` tooling is retired (ADR 0075). `cmsctl` is a C++26 CMake target
under `cmsctl/`; no crate is built or shipped by this repository. Rust remains a judge task language
inside the isolated judge toolchain only, never a build-time dependency of the platform.

## TypeScript

| Package | Version | Licence | Used for |
|---|---|---|---|
| bun | 1.3.14, pinned by `packageManager` | MIT | runtime for the gates only |
| ajv | ^8.17.1 | MIT | JSON Schema validation in the content gate |
| @types/node | ^26.6.6 | MIT | types for the gate scripts |
| tailwindcss | 4.3.3 | MIT | build-time CSS generation |
| @tailwindcss/cli | 4.3.3 | MIT | the `build:css` command |
| daisyui | 5.7.50 | MIT | component classes, CSS only |
| @webtui/css | 0.1.10 | MIT | the terminal-idiom reference (ADR 0078); base stylesheet imported, components adopted row by row |
| htmx | 4.0.0, vendored | 0BSD | partial page updates; no build step |
| CodeMirror | 6 | MIT | the editor island |

## Images

| Image | Tag | Licence | Role |
|---|---|---|---|
| `postgres` | 18.6 | PostgreSQL | 6 logical databases on one PostgreSQL 18 cluster |
| `caddy` | 2.11.7 | Apache-2.0 | TLS 1.3, routing, rate limits, CrowdSec bouncer (`deploy/proxy` build) |
| `crowdsecurity/crowdsec` | v1.8.2 | MIT | LAPI and in-band `crowdsecurity/appsec-virtual-patching` |
| `smallstep/step-ca` | 0.29.0 | Apache-2.0 | internal PKI, 24h mTLS leaf certificates |
| `dxflrs/garage` | v2.1.0 | AGPL-3.0 | unmodified S3-compatible object store on 3900 |
| `valkey/valkey` | 9.0.3 | BSD-3-Clause | shared read cache, `allkeys-lfu` |
| `nats` | 2.12.2-alpine | Apache-2.0 | JetStream over the 5 streams in `deploy/nats/streams.json` |
| `otel/opentelemetry-collector-contrib` | 0.141.0 | Apache-2.0 | OTLP 4317/4318 receiver; one collector per profile (`otel-collector-lean`, `otel-collector-apm`, 4317) |
| `victoriametrics/victoria-metrics` | v1.130.0 | Apache-2.0 | obs-lean metrics (30d retention) |
| `victoriametrics/victoria-logs` | v1.35.0 | Apache-2.0 | obs-lean logs (14d retention) |
| `victoriametrics/victoria-traces` | v0.9.0 | Apache-2.0 | obs-lean traces (14d retention) |
| `grafana/grafana` | 13.3.0 | AGPL-3.0 | obs-lean dashboards, loopback only |
| `signoz/signoz` | v0.144.0 | MIT (Enterprise licence applies only to `ee/` directories; no Enterprise code enabled) | obs-apm UI/API |
| `signoz/signoz-otel-collector` | v0.144.0 | MIT | obs-apm OTLP receiver -> ClickHouse exporters (`clickhousetraces`, `signozclickhousemetrics`, `clickhouselogsexporter`) |
| `signoz/signoz-schema-migrator` | v0.144.0 | MIT | creates/updates ClickHouse tables before SigNoz starts |
| `clickhouse/clickhouse-server` | 25.8 | Apache-2.0 | obs-apm traces/logs/metrics store; also runs retention verification |
| `restic/restic` | 0.18.0 | BSD-2-Clause | encrypted Garage data + meta snapshots (base of `deploy/backup`); repository password lives in a backup-host secret file and offsite credentials are append-only |
| `busybox` | 1.37.0 | GPL-2.0-only | `obs-guard` profile guard |

Every one of these is pinned by digest in `deploy/docker-compose.yml`, and the `FROM` lines in
`deploy/` carry digests too. A tag without its matching digest changes nothing: the digest is what
runs.

Application images (`gateway`, `auth`, `control`, `bank`, `classroom`, `submission`, `judge`,
`generator`, `database`, `backup`, `proxy`) are built from this repository by
`deploy/services/Dockerfile`, `deploy/postgres/Dockerfile`, `deploy/backup/Dockerfile`, and
`deploy/proxy/Dockerfile`; their bases are digest-pinned and no public registry tag is required.
All eight service definitions have executable CMake targets (`deploy/services/targets.json`):
`gateway`, `judge`, `generator`, `auth`, `control`, `bank`, `classroom`, and `submission`.

CrowdSec Hub rules (`crowdsecurity/appsec-virtual-patching` and the Caddy collection) are fetched
by `cscli` at container start because the pinned `cscli` has no per-item version pin; the engine
image is digest-pinned and the rule set is scoped. This floating-rule dependency is an accepted
residual with a digest-pinned engine and a narrow rule set.

The retired stack's `seaweedfs`, `prom/prometheus`, and `prom/node-exporter` images are no longer
part of the deployment. Grafana moved under the mutually exclusive `obs-lean` profile.

## Tools

| Tool | Version | Licence | Used for |
|---|---|---|---|
| gcc / g++ | workspace/gate/build **16.2.0**, from `gcc:16.2.0-trixie`, digest `gcc@sha256:07280eb2e744f1b7a2d8d4a3894c089ea07266c109758afc388a634bd098e4eb`; judge runtime **14.2.0-19** (Debian trixie `gcc`/`g++`) | GPL-3.0-or-later WITH GCC-exception-3.1 | every C++ translation unit: the workspace build, the gate, the service images, and the judge/generator sandbox compilers (GCC 16.2.0; the judge image ships Debian trixie GCC 14.2.0-19) |
| pgschema | 1.13.4 | Apache-2.0 | schema plan and apply |
| ccache | 4.11.3 | GPL-3.0 | compiler cache for the falsification harness |
| isolate | v2.7 | GPL-2.0 | sandbox |
| testlib | 0.9.41 | MIT | checker library |
| Trivy | 0.66.0 | Apache-2.0 | security gate |
| age | current | BSD-3-Clause | backup encryption |
| WAL-G | **3.0.10** (`wal-g-pg-22.04-amd64.tar.gz`, sha256 `5dac31ca337fda10a0e22cf722ee751cd64d4b972fb99fe3cedac1f73f5a2fa4`) | Apache-2.0 | PostgreSQL WAL archiving and PITR, PGP public-key encryption, time-based 30d PITR / 90d monthly retention |
| restic | **0.18.0** | BSD-2-Clause | encrypted offsite snapshots of Garage data + meta; prune runs only on the isolated offline host |
| step-ca | **0.29.0** | Apache-2.0 | internal CA issuing 24h mTLS leaf certificates |
| docker compose | v2 (host requirement) | Apache-2.0 | `tools/check-deploy.sh` config validation |
| python3 | stdlib only (host requirement) | PSF-2.0 | `tools/check-deploy.sh` structured checks |
| aws CLI | host requirement on the isolated verifier host | Apache-2.0 | restore drill S3 fetch of every submission object for SHA-256 comparison |
| garage CLI | from `dxflrs/garage:v2.1.0` on the verifier host | AGPL-3.0 | restart the restored Garage server during the restore drill |
| curl | host/backup requirement | curl | WAL-G download, restored Garage health probe |
| dbmate | not yet pinned in this tree | MIT | per-service forward migrations (planned; absent from the deploy pin set) |
| squawk | not yet pinned in this tree | Apache-2.0 | migration lock linter (planned; absent from the deploy pin set) |
| Arundina Sans Mono | — | GPL-2+ | monospace for code and for digits that must line up, licence text beside the file |
| Inter | 21 | OFL-1.1 | Latin prose face, licence text beside the file |
| Prompt | 12 | OFL-1.1 | Thai face, licence text beside the file |
| Trirong | 17 | OFL-1.1 | display face for titles, licence text beside the file |

The compiler is pinned by image tag rather than by a distribution package: the service image builds on
`gcc:16.2.0-trixie`, CI runs that same tag, and `cmake/ProjectSettings.cmake` refuses to configure under a
compiler that is not GNU or is older than `CMS_MIN_GCC_MAJOR` (16). A development host therefore needs
g++ 16 or newer; the gate's own run reports `g++ (GCC) 16.2.1`. The judge runtime image installs the
Debian trixie distribution packages `gcc`/`g++` **14.2.0-19** alongside python3, pypy3, OpenJDK 21, and
rustc for the sandbox language manifest.

ADR `0043` requires one exact compiler version, enforced at configure, with every build running inside the
image above. That enforcement is not built yet, so the floor rule described here is the one in force; the
digest is recorded now because it is the fact the enforcement will pin, and because every deployment image
in `deploy/docker-compose.yml` is already pinned by digest while the toolchain that produces them was not.

### Compiler cache

`tools/cpp/falsify.ts` builds one staged tree and plants a defect into its demo reference for each case. The tree
is named by a digest of the source and configuration it is built from and of the checkout path, so a second run in
the same checkout state lands on the same directory and reuses the first run's build products; a changed source or
preset gets its own directory instead of a stale build, and a tree whose staging did not finish is staged again
(the `.staged` marker). The planted defect is not part of that digest: it is written into the demo reference,
rebuilt for every case, and a case is judged only when the rebuilt binary is newer than the source it plants, so
one case cannot be decided by another case's build.

The harness does **not** need `ccache`. It is an optimisation only: a machine without it builds the same tree once
and takes the same time it always did, and the harness refuses only when a launcher is configured and the binary it
names is missing (a broken environment, not a plain one).

**Measured, 2026-11-16: 1 hit of 121 compiles on the run that staged the tree, and 6 hits of 6 compiles on the run
that reused it** (the `cache` line states this run's delta, not the cache's lifetime totals). A tree at a fresh
temporary path could never hit: the preprocessed source carries that path and `CCACHE_BASEDIR` does not rewrite
line markers (measured 2026-11-14: 0 hits of 476 compiles). The fixed path is what lets the later run's per-case
reference rebuilds hit.

Wall time on this machine, back to back on the same checkout state: the run that staged the tree took 4162.4 s;
the run that reused it took 3373.8 s. The difference is the baseline sanitizer build, which the reused tree skips
(its build step takes 1.2 s, and staging/configure are unchanged); the two clang-tidy passes dominate either way.

To get it: install the distribution package (`pacman -S ccache`, `apt install ccache`, `brew install ccache`),
or take the release at tag `v4.11.3` from the project's releases and build it with CMake — the harness only
needs the binary on `PATH`.

### The analyser the C++ gate runs

`check:cpp`'s findings belong to one clang-tidy version. Debian 13 ships 19.0, which reports fourteen pre-existing
findings on the tree 23 reports none on, so the analyser is pinned the way the compiler is (ADR 0043 §6):

| What | Version | Pinned by |
|---|---|---|
| clang-tidy | 23.1.9 | `deploy/runner/Dockerfile`, the exact LLVM package `1:23.1.9~++20261228023718+f0b172f3201d-1~exp1~20261228023834.110` |
| clang (the compile database it reads) | 23.1.9 | the same LLVM package set |
| bun (the gates' runtime) | 1.3.14 | `deploy/runner/Dockerfile`, the release `bun-linux-x64.zip` checked against `sha256:951ee2ae…e848f` |
| the base image | `gcc@sha256:07280eb2e744f1b7a2d8d4a3894c089ea07266c109758afc388a634bd098e4eb` | the `FROM` line, by digest |

To get it outside the image: add LLVM's repository for trixie (`deb http://apt.llvm.org/trixie/ llvm-toolchain-trixie-23
main`) and install `clang-tidy-23` at that exact version. The gate prints the version it actually used on every run, so a
result and the tool that produced it are always reported together.

### The security gate's tier, and the runner's user

`check:security` — secrets, fixable CVEs, deployment hardening — scans with Trivy in a container, so it needs the
docker daemon. The fast tier runs inside a container that is deliberately given no socket, so the scan cannot
pass there and is not one of its steps; it belongs to the full tier (`bun run gate:all`) and to CI's `security`
job, which runs nightly and on demand. The cost, stated rather than hidden: a Dockerfile that declares no
non-root user is reported by the nightly proof, not by the push that adds it.

The runner image `check:cpp` uses declares `USER runner` (uid/gid 1000). Every path its gate legitimately writes
is named in the image — the runner user home and the caches below it — plus the build tree inside the mounted checkout;
a write anywhere else is refused. The analyser version is still read from `clang-tidy --version`, which the gate
prints beside its verdict.

### Obtaining the pinned schema tool

The gates look in `${XDG_DATA_HOME:-$HOME/.local/share}/cms-learn/tools` first, then the
package caches. A copy there survives a cache clean, which has already removed the pin twice.

`pgschema` renders and applies the migration plan in `deploy/plan`, and the plan is only comparable if the
version that renders it is the version the plan was rendered by. The gates therefore resolve this pin
through one place, `tools/pinned-pgschema.sh`, which refuses to run any other version rather than reporting
a mismatch as drift. The version above is the pin, and this table is what the refusal names.

The resolver also looks, best-effort, in the local package caches a machine may still be holding the
package in: the AUR helper caches (yay, paru) and `/var/cache/pacman/pkg` on Arch, `/var/cache/apt/archives`
on Debian and Ubuntu, `/var/cache/dnf` and `/var/cache/yum` on Fedora and RHEL, and Homebrew's cache on
macOS. An entry counts only when it is executable and reports exactly the pinned version — a `.pkg.tar.zst`,
`.deb`, `.rpm` or bottle is not one, so a cache that keeps only the archive helps nobody and is skipped.

To get it:

```bash
# 1. a 1.13.4 binary you can lay hands on, in a directory of its own
#    (Arch, if the package cache still holds the unpacked binary beside the package)
ls ~/.cache/yay/pgschema-bin/            # pgschema-bin-1.13.4-x86_64 is the binary itself

# 2. otherwise take the release built for this platform from the project's releases, at tag v1.13.4,
#    and unpack it; nothing here downloads it for you

# 3. check it and put it where the gates look first
<dir>/pgschema --version                 # must print 1.13.4
export PATH="<dir>:$PATH"                # the resolver checks the version, not the directory
# or name it outright, which the resolver also accepts:
export CMSLEARN_PGSCHEMA=/<dir>/pgschema
```

The refusal fires before `initdb`, before a render and before an apply: a version mismatch cannot leave a
half-built plan behind. If the pin moves, change this table and update the reviewed plan in `deploy/plan`.

## Rules

- Production runs containers only. A host package is a decision to raise, not an implementation detail.
- Dev may install natively: the bootstrap discovers a package manager and falls back to the pinned
  release binary for the detected OS and architecture.
- A new dependency needs a row here and a line in the ADR or plan step that introduced it, in the same
  commit.
