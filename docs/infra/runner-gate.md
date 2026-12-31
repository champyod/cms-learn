# Running the whole C++ gate as the runner user

`check:cpp` is the C++ half's verdict, and it belongs to one image: `cms-runner:gcc16`, built from
`deploy/runner/Dockerfile` (ADR 0043). The image declares `USER runner` (uid/gid 1000) and names every
path its gate may write. This page is the recipe for running the **whole** gate inside that image as
that user — configure, build, the cases, the static analysis — with the services the cases need, and
what the recipe produced on the runner.

A build inside the image proves the toolchain. It does not prove the gate: the gate is configure +
ctest + clang-tidy, and eleven `api_*_e2e` cases start a scratch PostgreSQL cluster, apply the schema
plan with the pinned `pgschema`, and one of them starts a container through the Docker socket. When
those are missing the cases fail or skip, the gate stops before the analysis, and the half that costs
the wall time is the half nobody saw.

## What the image carries, and what this recipe adds

| The gate needs | Where it comes from |
|---|---|
| g++ 16.2.0, clang 23.1.9, clang-tidy 23.1.9, cmake, ninja, bun 1.3.14 | the image |
| `pgschema` 1.13.4 — every `api_*_e2e` case applies `deploy/plan` through `tools/apply-plan.sh`, which refuses any other version | this recipe: the pinned release binary, digest checked, on `PATH` |
| `initdb`, `pg_ctl`, `psql` for those same cases | this recipe: `apt-get install postgresql postgresql-client` in a root phase |
| a reachable object store for the store proof (`api_object_readers_e2e`) | `check-objects` and `tools/cpp/gate.ts` start `tools/fake-store.ts` inside the container and pass its loopback URL as `CMSLEARN_S3_ENDPOINT`; the gate container needs no docker CLI and no socket |
| the published static asset `web/public/app.css` — `api_render_e2e` asserts `/static/app.css` is served with the published bytes, and that file is generated, not committed | this recipe: `bun install --frozen-lockfile && bun run build:css` before the gate, with `bunx` on `PATH` |
| the source-pinned dependencies | a prefix built by `tools/bench/supply-chain/install-source-deps.sh`, mounted at `/home/runner/deps` and named by `CMAKE_PREFIX_PATH` |

The rule the two phases keep: the root phase adds only tools, and the ones it adds are the tools the
gates resolve outside the image (`deploy/runner/README.md` names them and why they are not in it).
Everything the verdict is a claim about — compiler, analyser, runtime — is the image's, unchanged.

## The recipe

Prepare the one tool a volume carries once:

```sh
# the pinned schema tool, digest-checked against db/schema/Dockerfile
docker run --rm --network host -v cms-runner-tools:/out alpine sh -c '
  apk add --no-cache curl >/dev/null
  curl -fsSL -o /out/pgschema \
    https://github.com/pgplex/pgschema/releases/download/v1.13.4/pgschema-1.13.4-linux-amd64
  echo "abce75a704ce411a8f9d1dcc786573d7e0e6dcc6b060a0e6b66a1550ed734bdb  /out/pgschema" | sha256sum -c -
  chmod 0555 /out/pgschema'

docker run --rm -v cms-runner-tools:/out alpine chown 1000:1000 /out/pgschema
```

Then one container: a root phase that installs the rest, and the gate as the host uid (`runner` when
that is 1000, the uid the image names):

```sh
docker run --rm -i --name cms-gate --network host --group-add 0 --user 0 \
  -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
  -v <tree>:/src \
  -v <deps>:/home/runner/deps:ro \
  -v <cache>:/home/runner/.cache \
  -v cms-runner-tools:/home/runner/bin \
  -w /src cms-runner:gcc16 bash -s <<'IN'
apt-get update -qq && apt-get install -y -qq postgresql postgresql-client curl
ln -sf /opt/bun-linux-x64/bun /usr/local/bin/bunx
getent group "$HOST_GID" >/dev/null || groupadd -g "$HOST_GID" cms
getent passwd "$HOST_UID" >/dev/null || useradd -u "$HOST_UID" -g "$HOST_GID" -M -d /home/runner -s /bin/bash cms
mkdir -p /home/runner/.cache/{tmp,ccache,bun}
chown -R "$HOST_UID:$HOST_GID" /src /home/runner/.cache
exec setpriv --reuid="$HOST_UID" --regid="$HOST_GID" --groups=0 --inh-caps=-all --bounding-set=-all \
  env HOME=/home/runner XDG_CACHE_HOME=/home/runner/.cache \
      CCACHE_DIR=/home/runner/.cache/ccache BUN_INSTALL_CACHE_DIR=/home/runner/.cache/bun \
      TMPDIR=/home/runner/.cache/tmp CMAKE_PREFIX_PATH=/home/runner/deps \
      PATH=/home/runner/bin:/usr/local/bin:/usr/bin:/bin \
  bash -c 'cd /src && if [ ! -s web/public/app.css ]; then
             bun install --frozen-lockfile && bun run build:css
           fi && bun run check:cpp'
IN
```

`<tree>`, `<cache>` and `<deps>` are directories owned by the host's uid/gid. The recipe carries the
host `HOST_UID`/`HOST_GID` into the container and the
root phase creates that passwd entry when the image has no user with that id (`runner` is 1000): the
scratch PostgreSQL cluster's owner is resolved with `id -un`, so a uid with no entry fails
`initdb` with `id: cannot find name for user ID <uid>` and `[!!] initdb failed`. Build the
source-deps prefix on the host with `install-source-deps.sh`, then mount it read-only. The store is
started inside the container by the gate, so the container needs no daemon access of any kind.

Prove which tree the gate is about to judge. `<tree>` may be a volume with no `.git`, so compare
hashes rather than trust the copy date: make a manifest from the commit on the side that has git, and
check it inside a container mounted at `/src` —

```sh
git -C <checkout> archive <commit> | tar -x -C <scratch>
( cd <scratch> && find . -type f -print0 | xargs -0 sha256sum ) > manifest
docker run --rm -i -w /src -v <tree>:/src alpine sha256sum -c - < manifest
```

Every line must read `OK`. One `FAILED` line means a different tree, not a flaky case — a verdict on
a tree nobody can name is a verdict about nothing.

## The traps, and why the shape is this shape

- **The gate container never holds the docker socket.** A container handed `/var/run/docker.sock`
  can start a privileged container and mount the host's filesystem, so a lane that is otherwise
  isolated stops being isolated the moment it is given the socket. `tools/fake-store.ts` runs inside
  the container and the case is given its loopback `CMSLEARN_S3_ENDPOINT`; the store proof needs no
  daemon access.
- **The schema tool is pinned too.** Without `pgschema` 1.13.4 on `PATH` every `api_*_e2e` case fails
  with `apply-plan failed — the committed plan in deploy/plan was rendered by 1.13.4, and a different
  version renders a different plan`, and that message points at `docs/dependencies.md`. The digest to
  check against is the one `db/schema/Dockerfile` builds the deploy image from.
- **Both phases name their user; the image's default is not a decision.** The container starts with
  `--user 0`, the root phase proves `id -u` is 0 before it touches dpkg and creates the host uid's
  passwd entry when the image has no user with that id, and the gate runs as that uid (`setpriv` drop
  below). An image tag that changes its default user then moves nothing: a phase that is root by
  coincidence is the same defect class as a result decided by machine speed.
- **The gate container reads its script from stdin, so it needs `-i`.** Without `-i` `bash -s`
  receives an empty script, exits 0, and the recipe looks like a passing run that ran no case; the
  manifest check below carries the same flag for the same reason.
- **`/src` must belong to 1000.** The root phase runs `apt-get` as root; anything it creates under the
  tree (a log directory, for instance) would be refused to the gate afterwards. Chown the tree after
  the install, in the same container.
- **The source-deps prefix must be built against this image's libc.** The service image's trixie
  libc is older than a rolling host's; build the prefix on a trixie host or in the container so the
  static libraries do not reference symbols the image's glibc cannot export.
- **The tree path must stay `/src`.** CMake records the configure directory in its cache; a tree
  configured at another path is refused as a moved tree rather than rebuilt.
- **The sanitizer build tree is the disk cost.** The build tree plus the analysis database is several
  gigabytes; a machine that runs out mid-build fails as `No space left on device`, not as a finding.
- **`build:css` needs `bunx`, and the image links only `bun`.** `package.json` builds the published
  stylesheet with `bunx @tailwindcss/cli`, and the image's last bun step writes one symlink. Without
  `/usr/local/bin/bunx` the asset step dies with `bunx: command not found` (exit 127), `app.css` is
  never written, and `api_render_e2e` then fails three assertions about `/static/app.css` — a red gate
  that says nothing about the C++ half.
- **The published static asset is generated, not committed.** `web/public/app.css` comes from
  `bun install --frozen-lockfile && bun run build:css`; a tree taken from `git archive` does not carry
  it.
- **The store proof uses the loopback address it is given.** `api_object_readers_e2e` reads
  `CMSLEARN_S3_ENDPOINT` from the gate; when a gate starts `tools/fake-store.ts` on a loopback port,
  the case must run in the same network namespace as the store (it does, inside the gate container).
- **A tree volume is only the commit it was copied from.** Two measured failures come from trusting
  the path. A snapshot of an older tree reported `services/api/src/generation_page.cpp:122
  performance-string-view-conversions`, which the tree's own commit does not have: red at `beccd34`,
  clean at `7c7b544` — a red gate that says nothing about the tree the page names. And a volume
  shared with another writer was overwritten mid-run with part of a newer commit, so the build failed
  on `undefined reference to cms::generate::ask_again` with half the commit in place. Hash the
  mounted tree against the commit before the run, and give a verdict a volume nobody else writes to.
- **A crashed engine ends the run, not the recipe.** The Docker Desktop VM on the runner has died
  mid-build before (`Bus error (core dumped)`, `rpc error: code = Unavailable … EOF`), and it can
  also wedge after the run starts: the API then answers `500 Internal Server Error` on every route
  while `wsl -l -v` still says the distro is `Running`. Nothing in the container is recoverable at
  that point; the run is lost, and the machine has to be restarted before another one starts.

## What it produced on the runner

Measured on the runner (`m5`), 2026-11-22, image built from this tree's `deploy/runner/Dockerfile`,
from the tree at `a9738df`:

| Fact | Value |
|---|---|
| the command | `bun run check:cpp` → `tools/gate-lock.sh` → `tools/cpp/gate.ts` |
| the user the gate ran as | `runner`, uid 1000, gid 1000, groups `1000 0` |
| the verdict | `cpp gate — 59 target(s) built · 220 case(s) passed · 147 unit(s) analysed in 4 worker(s) in 683 s · 0 finding(s)` — re-run at `327d0f9` after the analyser stopped being handed a GCC-only flag; the live-database cases are listed as skipped and named, and the store proof runs against its own S3 |
| the tools it printed | `g++ (GCC) 16.2.0` / `Debian clang version 23.1.6` / `Debian LLVM version 23.1.6` |
| the services the cases used | PostgreSQL 17.12 (server and client, installed in the root phase), Docker 28.5.1 through the mounted socket, `pgschema` 1.13.4 for every `api_*_e2e` schema apply |
| skips | the Catch2 live-database cases, printed by name on the verdict line as `(CMSLEAN_TEST_DSN is not set)` |
| the gate's exit | 0 |

The first run of the recipe (at `d01f0ae`) reported four findings in `generator/` —
`certify_checks.cpp:147` and `certify.cpp:789` `performance-unnecessary-value-param`,
`certify_checks.cpp:149` and `certify.cpp:791` `performance-move-const-arg` — the same four the
analyser reported natively, which is how the static half came to be run inside the image at all. They
were fixed in the source, and the analysis has reported zero since.

Two commits in between were red before the analysis: `api_settings_route_e2e` and `api_model_admin_e2e`
failed on every host at `df63a7a` (the settings page's effect sentence and the model page's form
tokens), so the gate stopped at ctest. Their fix is part of the 217 above, which is why the count is
217 rather than the 215 those two cases were missing from.

## What a write outside the named paths does

The image names what the gate may write: the caches under `/home/runner/.cache` and the build tree
inside the mounted checkout. Everything else is refused, checked in the same container as the gate's
own user:

| Path | Result |
|---|---|
| `/home/runner/.cache/tmp`, `/home/runner/.cache/ccache`, `/home/runner/.cache/bun` | written |
| `<tree>/build` | written |
| `/usr/local/bin`, `/etc`, `/opt`, `/root`, `/usr/lib`, `/home`, `/var/lib`, `/srv` | refused (`EACCES`) |

The refusals are what makes the analyser safe to point at a checkout: the gate executes code from the
tree it judges, and a user that can rewrite `/usr/local/bin` or `/etc` can take the image with it.

## Cases that do not run

A case that cannot start its cluster exits 77 with the missing tool named (`skipped: initdb is not
installed`), and ctest records it `Skipped`. The gate tolerates a skip **only** for the live database,
prints every skip by name on the verdict line, and never for the store proof: if
`api_object_readers_e2e` does not run, the gate fails by name rather than passing quietly.

A run with `CMSLEAN_TEST_DSN` unset therefore ends with its live-database cases listed as
`skipped: <name> (CMSLEAN_TEST_DSN is not set)` — visible, and not counted as a pass. Setting it needs
a server with the plan applied; that is the deployment's job (`deploy/`), not this recipe's.

## Rebuilding the volumes from scratch

A runner that lost its volumes — a prune, a reset, a fresh machine — needs four things restored
before the gate can judge anything, and each one fails in a way that names something else.

- **The credential helper.** `docker build` and `docker pull` fail over ssh with
  `error getting credentials … A specified logon session does not exist`, from the Windows
  credential store rather than from the registry. Point the CLI at an empty configuration with
  `--config %TEMP%\dc-empty`; the pulls then run unauthenticated and succeed.
- **The source-deps prefix.** Rebuild it with `tools/bench/supply-chain/install-source-deps.sh` at
  the pins `docs/dependencies.md` and `tools/bench/supply-chain/pins.json` record.
- **`make`.** The image carries the compiler and the analyser and not the build program, so a
  preset that names Unix Makefiles dies with `CMAKE_MAKE_PROGRAM is not set` after the dependency
  install has already succeeded.
- **The schema tool.** Rebuild the tools volume with the digest check above; without it the
  live-database cases fail on apply-plan and the message points at `docs/dependencies.md`.

A from-scratch dependency build is hours on a four-core runner, and `openssl` is the long pole, so
leave the volumes in place between runs: the second run reuses them and the gate takes minutes.

## Carrying results out of the toolchain root

A harness that builds on the lab host and needs its output after the run copies that output out of the toolchain root
before the clear, because the clear removes the whole root. It must then remove its own copy before it calls
the operator tool's `clear`: the tool compares the home directory with the baseline it recorded
before provisioning, and an entry that was not there makes the clear refuse - correctly, because leaving the
machine as it was found is the only reason the tool exists. The tool never learns to tolerate entries outside
the root; the carrier removes them instead.

## Disk on the runner

The heavy lane (`.github/workflows/ci.yml`, `cpp-full`) measures `/` with `df -h` before the build and
once more after the job, so a run that shrinks the disk leaves both numbers in the log instead of a later
write error naming a file. Before the build it prunes dangling images and stopped containers and then
asserts a 10 GiB floor: a shortfall is reported as "N GiB short" with the cleanup that fixes it.

The source-deps prefix is installed outside the tree and reused between runs; deleting it to "free
space" costs more disk and more time, not less. `check:ci-disk` fails by name if the measurement, the
floor or the cleanup disappears from the workflow.
