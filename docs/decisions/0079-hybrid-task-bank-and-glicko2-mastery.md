# 0079 Hybrid immutable task bank and Glicko-2 adaptive mastery

Status: accepted · partially superseded by 0094

## Context

Git-authored tasks (`content/`) need deterministic, idempotent imports without clobbering tasks
created or edited directly in the web UI or generator. Meanwhile, learners practicing across the
USACO ladder and IOI path need difficulty-appropriate recommendations that target weak topics without
adding a track-specific "level" column to tasks.

## Decision

Model `cms_bank` as a hybrid immutable-snapshot bank backed by PostgreSQL (`task_revisions`) and
Garage S3 content-addressed archives:

- Every revision carries an explicit `ownership_mode` (`git_managed` or `platform_managed`). Git
  imports never overwrite `platform_managed` revisions.
- No task revision can transition to `status = 'published'` without a `verified` row in
  `certification_records` produced by `judge` (enforced by database `CHECK` constraints and service
  guards).
- Track reachability and visibility grants (`task_visibility_grants`) filter tasks server-side inside
  PostgreSQL queries.
- Maintain per-topic (`user_topic_ratings`) and overall (`user_overall_ratings`) Glicko-2 mastery
  ratings. Recommendations prioritize the learner's weakest topics inside their active track stage
  and select tasks inside a 60%-75% predicted solve-probability "flow zone".

## Rejected Alternatives

- **Git-only authoring**: blocks teachers and the generator workflow from producing drafts without
  direct repository write access.
- **Mutable in-place task rows**: breaks historical rejudge reproducibility and certificate
  provenance.
- **Per-track task levels**: duplicates corpus entries and ranks the same task inconsistently across
  tracks.

## Flip Conditions

- Empirically measured learner retention indicates a different target solve-probability band than
  60%-75% (configurable per request without schema changes).
- Task bank volume requires full-text search offloading beyond PostgreSQL GIN indexes.

## Consequences

- Every published task has immutable archive bytes, clear ownership, and machine-verified
  certification evidence.
- Adaptive recommendations stay transparent, explainable, and strictly scoped to track stages.
