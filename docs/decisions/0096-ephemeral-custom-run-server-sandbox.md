# 0096 Ephemeral custom-run execution uses the server-side nsjail sandbox

Status: proposed

## Context

On a per-task solver page, learners need to test their code without creating a graded submission:
running against the task's public sample cases and against their own custom `stdin` input.
The browser already embeds CodeMirror 6 with official Lezer grammars for C17, C++11 through C++23,
Python 3 (CPython and PyPy), Java LTS, and Rust (ADR 0094, `web/public/island.js`), currently
measured at 611,241 bytes raw and 206,837 bytes (202 KB) gzipped.

Executing untrusted code inside the browser via WebAssembly requires heavy runtime downloads and
diverges from the real judge environment: even Python alone via Pyodide requires roughly a 6.4 MB
initial download and 4 to 5 seconds of startup before code executes, while matching C17 through
C++23, Java LTS, and Rust toolchains are far heavier and cannot match Linux `nsjail`, Kafel
seccomp-BPF, cgroups v2 memory limits, or compiler flags (`-std=`, `-O2`, `-static`). It would
also weaken the strict Content Security Policy by requiring WebAssembly execution allowances.

## Decision

- Run ephemeral sample tests and custom-input scratchpad executions on the existing server-side
  `nsjail` judge workers rather than inside the browser via WebAssembly.
- Keep Run and Submit completely separated at the contract and storage layers when backend wiring
  begins:
  - Add an ephemeral `JUDGE_JOB_KIND_CUSTOM_RUN` kind to `proto/cms/v1/judge.proto` with bounded
    `stdin` input and bounded `stdout`, `stderr`, compiler output, time, and memory responses.
  - Route custom runs over a dedicated subject or lower-priority consumer on `CMS_JUDGE_JOBS` so
    bursty Run traffic cannot starve graded submissions.
  - Add a rate-limited RPC on `SubmissionService` (`proto/cms/v1/submission.proto`) and a
    CSRF-protected, Valkey-rate-limited gateway route (`POST /tasks/<slug>/run`) streaming events
    through the existing `JudgeEventBridge` and SSE pattern.
  - Never write custom-run attempts to `submissions`, `submission_runs`, learner progress, or
    ratings, never emit `SubmissionGradedEvent`, and never expose hidden test archives.
- Keep the in-browser editor on the existing CodeMirror 6 and Lezer stack (`web/island/editor.ts`)
  with zero new third-party editor or WASM runtime packages, preserving strict `style-src 'self'`
  and the progressive-enhancement plain `<textarea>` submission fallback.
- For UI-only design work in `design/pages/task.tsx`, render the split-pane statement, CodeMirror 6
  scratchpad, sample selector, and custom-input runner panel without performing any client-side or
  server-side code execution.

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Browser
    participant UI as Per-task Page (CodeMirror 6)
  end
  box Gateway
    participant GW as cms-gateway (CSRF + Valkey rate limit)
  end
  box Submission and Event Mesh
    participant Sub as cms-submission
    participant NATS as CMS_JUDGE_JOBS / CMS_JUDGE_EVENTS
  end
  box Isolated Execution
    participant Judge as cms-judge (nsjail + Kafel + cgroups v2)
  end

  UI->>GW: POST /tasks/<slug>/run (source, language, sample or custom stdin)
  GW->>Sub: Ephemeral custom-run RPC (no graded row written)
  Sub->>NATS: Publish JUDGE_JOB_KIND_CUSTOM_RUN (low-priority subject)
  NATS->>Judge: Consume job (hidden test archive never attached)
  Judge->>NATS: Stream compile/stdout/stderr/time/memory JudgeEvent
  NATS->>GW: JudgeEventBridge -> SSE frame
  GW-->>UI: Live scratchpad output
```

## Rejected Options

- **In-browser WebAssembly execution (Pyodide, C++/Rust/Java WASM toolchains)**: rejected due to
  multi-megabyte cold downloads, multi-second startup latency, incomplete parity with judge flags
  and limits, and CSP relaxation requirements.
- **Monaco Editor**: rejected in favor of the already-adopted CodeMirror 6 Lezer stack (ADR 0094)
  because Monaco ships roughly 2.39 MB raw (580 KB gzipped) core plus 342 KB CSS before language
  workers and conflicts with strict `style-src 'self'` and Shadow DOM styling.
- **Routing custom runs through `CreateSubmission`**: rejected because scratch runs must never
  pollute graded submission history, progress counters, Glicko-2 ratings, or classroom similarity
  cohorts.

## Flip Conditions

- Revisit browser-side execution only if an offline-first mode without server connectivity becomes
  a product requirement and a reduced single-language subset (such as Python only) is accepted.
- Revisit Monaco only if multi-file IDE navigation, LSP diagnostics, or diff editors are added and
  the larger bundle and CSP trade-offs are explicitly accepted.
