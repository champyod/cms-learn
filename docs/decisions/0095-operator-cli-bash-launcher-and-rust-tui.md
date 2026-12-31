# 0095 Operator CLI: native Bash launcher plus Rust TUI crate

Status: accepted

## Context

Operators need one simple entry point (`./cms-learn`) for setup, lifecycle, status, exposure mode,
backups, upgrades, host checks and account creation, without installing Rust, Python or Node on the
production server. The existing C++26 `cmsctl/` binary remains the live control-plane RPC client and
must stay free of Rust manifests and database links (`tools/check-cli.sh`).

## Decision

- **Bash owns host and Docker glue.** The repo-root `./cms-learn` script and `scripts/cms-learn/*.sh`
  implement the subcommands, interactive prompts, reverse-proxy and port detection, secret generation,
  exposure switching, backup guards, host checks and the non-TTY/minimal fallback menu. They use
  only standard Linux server tools (`bash`, `docker`, `openssl`, `ss`, `awk`, `sed`, `find`, `stat`).
- **Rust owns the interactive TUI.** `cli/` is a zero-dependency Rust crate whose binary is built by
  the digest-pinned `cli/Dockerfile` stage and cached under `build/cli/`, gitignored. The launcher
  rebuilds it when any `cli/` source is newer, and falls back to the Bash menu when stdin/stdout is not
  a terminal, when `--no-tui` is passed, or when Docker or the binary is unavailable. The binary is
  statically linked (`x86_64-unknown-linux-musl` on Alpine).
- **Three edge modes share one contract.** `standalone` keeps the hardened Caddy + CrowdSec + AppSec
  edge on 80/443. An optional `UPSTREAM_TRUSTED_PROXIES` CIDR list makes Caddy trust only those
  front-proxy addresses for the client IP, never RFC 1918 blind; an unset value keeps the direct-edge
  overwrite. `reverse-proxy` removes the built-in TLS and CrowdSec/AppSec layers, binds Caddy's HTTP
  listener on a free `127.0.0.1:<port>`, keeps the gateway trusting the Caddy address, and prints the
  five-line reverse-proxy header contract (Host, X-Forwarded-For, X-Forwarded-Proto, X-Accel-Buffering,
  proxy buffering). `custom` keeps TLS on two explicit host ports. `deploy/proxy/sites.d/*.caddy` is
  a gitignored top-level Caddy import for operator-owned site drop-ins.
- **`cmsctl/` stays C++26.** It is untouched: the operator TUI launches the Bash subcommands, while
  `cmsctl` continues to call the control admin mTLS RPCs.
- **Account creation uses the running auth service.** `./cms-learn user add` pipes the hidden password
  to `cms_auth create-account` in the running `auth` container; that binary calls the new
  `AuthService.CreateAccount` RPC over local mTLS. `user list` calls the existing `ListAccounts` RPC.
  No raw SQL inserts are issued by the CLI.
- **Exposure mode is a Caddy overlay.** `private` injects a maintenance-gated handler in the generated
  runtime Caddyfile (admin and auth routes stay reachable); `public` removes it. The base `deploy/`
  contract files stay canonical, so `tools/check-deploy.sh` remains green. The generated overlay is
  written under `deploy/.runtime/` (gitignored).
- **Backups can be deferred.** `BACKUP_DEFERRED=1` lets the backup sidecar stay healthy while offsite
  S3 credentials and the offline-generated PGP public key are pending; `exposure public` refuses until
  `./cms-learn backup setup` records real values, and `status` shows a prominent warning.

## Chosen Flow

```mermaid
flowchart LR
  OP[Operator] --> L["./cms-learn (Bash)"]
  L -->|"TTY, no args"| T["cli/ Rust TUI (cached static)"]
  T --> L
  L --> CFG["deploy/.env + deploy/secrets"]
  L --> RUNTIME["deploy/.runtime Caddyfile + compose overlay"]
  L --> DC["docker compose"]
  L -->|"user add/list"| AUTH["cms_auth mTLS gRPC"]
  DC --> STACK["proxy, services, database, obs, backup"]
```

## Rejected Options

- **Node/TypeScript or Python CLI**: adds a host runtime and duplicates the Bash/Docker glue.
- **Extend `cmsctl/` with a Rust operator layer**: would place Cargo manifests near the C++ target and
  break `tools/check-cli.sh`; `cmsctl/` stays the live control-plane client.
- **Host Rust toolchain**: production servers have containers only; the static binary is built and
  cached by the digest-pinned Rust image.
- **Rewrite base `Caddyfile`/compose files at runtime**: would dirty tracked files or weaken the
  deployment contract gate; a generated overlay keeps the base contract exact.

## Flip Conditions

- Replace the Bash glue with Rust subcommands when the operator surface grows beyond setup/lifecycle.
- Replace the Caddy maintenance gate with a gateway setting when `site.maintenance_mode` is wired into
  the live gateway.
