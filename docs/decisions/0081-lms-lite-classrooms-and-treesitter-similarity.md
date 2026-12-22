# 0081 LMS-lite classrooms and Tree-sitter similarity review

Status: accepted

## Context

Schools and Olympiad camps need classroom workflows (announcements, assignments, rosters, late
policies, accommodations, gradebook export, simulated 5h Olympiad timers) alongside reliable code
similarity analysis that resists variable renaming, formatting tricks, and shared template boilerplate.
Similarity scores must never auto-penalize students; teachers require explainable visual evidence.

## Decision

Build `classroom` (`cms_classroom`) as a full LMS-lite service with:

- Organizations, classrooms, and dedicated Classroom Pages/routes: `Stream/Announcements`,
  `Assignments`, `People`, `Grades`, and `Similarity`.
- Due dates, late policies (`disallow`, `allow_full`, `penalty_per_day`), per-student extra time and
  deadline extensions (`student_accommodations`, with sensitive `reason` restricted to
  `classroom:manage`, redacted from `audit.audit_log`, and erased on `account_closed`), bulk CSV and
  SSO roster imports (capped at 2 MiB / 5,000 rows), and gradebook CSV exports (neutralizing formula
  injection prefixes `=`, `+`, `-`, `@`, `\t`, `\r`).
- Announcements sanitize `body_markdown` into `body_html` with the same strict HTML/zero-inline-`style=`
  policy as task statements.
- Simulated 5h personal Olympiad timers (`olympiad_timer_sessions`) enforced strictly against server
  UTC time (plus `student_accommodations.extra_time_seconds` and `late_policy = 'disallow'`),
  separating `in_window_score` from `upsolve_score` in `gradebook_entries`.
- Local Dolos-style similarity pipeline across C, C++, Python, Java, and Rust: Tree-sitter AST
  normalization (MIT-licensed grammars verified in SBOM), Winnowing k-gram fingerprinting, and corpus
  IDF boilerplate filtering. Bounded to max 500 submissions per run and max 2 concurrent runs per
  organization to prevent O(N^2) CPU/RAM DoS. Produces collusion cluster graphs
  (`similarity_clusters`) and paginated side-by-side line highlights
  (`similarity_pairs.highlights_json`, canonical `left_submission_id < right_submission_id`) strictly
  for human teacher review (365-day post-term retention; all access and decisions audited).

```mermaid
sequenceDiagram
  autonumber
  participant Teacher as Teacher (Browser)
  participant GW as gateway
  participant Cls as classroom (cms_classroom)
  participant Sub as submission (gRPC)
  participant S3 as Garage S3

  Teacher->>GW: Trigger Similarity Run for assignment
  GW->>Cls: TriggerSimilarityRun (cohort <= 500)
  Cls->>Sub: ListSubmissions for assignment
  Cls->>S3: Fetch source snapshots (sha256 verified)
  Cls->>Cls: Tree-sitter AST normalize + Winnowing + IDF filter
  Cls->>Cls: Persist similarity_clusters + pairs + line highlights
  Cls-->>Teacher: Paginated cluster graph + side-by-side diff for human review
```

## Rejected Alternatives

- **External SaaS plagiarism APIs (MOSS)**: leaks student submissions off-host, creates external
  availability risk, and offers weak support for school privacy notices.
- **Raw text/token diff without AST + IDF filtering**: flooded by shared competitive programming
  headers, fast-I/O templates, and trivial identifier renames.
- **Automated penalty enforcement**: unacceptable false-positive risk for legitimate textbook
  algorithms.

## Flip Conditions

- Very large camp cohorts (thousands of submissions per assignment) exceed synchronous worker RAM,
  requiring a dedicated NATS-queued similarity worker process.

## Consequences

- Student source code stays local to the deployment with zero third-party transfer.
- Teachers review clusters and exact highlighted AST-matched spans before recording any decision.
