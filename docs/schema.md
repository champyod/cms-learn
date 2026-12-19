# Schema

`deploy/schema/` is the only DDL in the repository, linked by `main.sql` and rendered by pgschema.
`deploy/roles.sql` runs before every apply, because a grant naming a role that does not exist fails
the whole migration.

## From source to database

One file is edited, three are committed, and nothing is applied by hand:

| Step | Command | Produces |
|---|---|---|
| edit | — | `deploy/schema/*.sql` |
| render | `pgschema plan … --output-sql --output-json` | `deploy/plan/0001_init.sql`, `.json` |
| seal | `sha256sum … > deploy/plan/CHECKSUMS` | the digests of those two files |
| apply | `tools/apply-plan.sh` | the schema, in the target database |

Rendering needs a target database to diff against and a second database for the plan scratch space.
The embedded plan server hangs on this host — it leaves an empty `/tmp/embedded_postgres_log*` and no
process — so both are passed explicitly:

```bash
pgschema plan --host "$PGHOST" --port "$PGPORT" --db cmslearn --user postgres \
  --plan-host "$PGHOST" --plan-port "$PGPORT" --plan-db cmslearn_plan --plan-user postgres \
  --file deploy/schema/main.sql \
  --output-sql deploy/plan/0001_init.sql --output-json deploy/plan/0001_init.json
```

A render is deterministic: two renders of the same source produced byte-identical SQL, and identical
JSON except `created_at`. The plan is therefore compared field by field with that field ignored, which
is what `tools/compare-plan.ts` does.

### Why applying goes through a wrapper

pgschema does not verify the plan it executes, and the apply is no longer bound to a stored plan: it is
desired state (`pgschema apply --file deploy/plan/0001_init.sql`), so a database is brought to what the
source declares. A plan rendered for one database could not be re-run and could not upgrade an existing
one, which is why the mode changed ([0063](decisions/0063-the-schema-is-applied-as-desired-state.md)).

The wrapper matters for the same reason it always did. A step edited to declare `text` where the source
declared an enum failed only when PostgreSQL rejected the resulting foreign key (`SQLSTATE 42804`); an
edit that stays valid SQL — a weakened grant, a dropped constraint, a renamed index — would have applied
silently.

`tools/apply-plan.sh` recomputes the digests against `deploy/plan/CHECKSUMS` and refuses before
connecting if they disagree. Every apply path calls it — the schema container, `make upgrade`, and a
manual run — so the reviewed file is the only file that can reach a cluster.

`check:schema` proves both halves hold: the committed pair still equals a fresh render of
`deploy/schema/main.sql`, and applying it leaves nothing to change (`No changes detected.`).
`check:schema:falsify` breaks the plan, the digests, and the source in seven ways and requires the
specific refusal each time, because a harness that crashes also exits non-zero.

## The server the plan needs

The plan requires **PostgreSQL 15 or newer**. One constraint needs it: `generation_artefacts_call_unique`
is `UNIQUE NULLS NOT DISTINCT (job_id, step, kind, locale, call_index)` — `deploy/schema/generation.sql:174`,
rendered to `deploy/plan/0001_init.sql:583` — and `NULLS NOT DISTINCT` is the PostgreSQL 15 spelling of
"these two NULLs are the same value".

What the deployment runs is much newer: `release.toml` pins `[images.database]` to `postgres:18.6` with
digest `sha256:979bccfde35445db618c65107d27d08c6c21339d8dc3ad4c830c6633947be0e4`, which renders into
`deploy/docker-compose.yml:191`, and `docs/dependencies.md` records 18.6. So the minimum and the pin agree,
with room between them: 15 is what a reader deploying against a distribution database has to meet, and the
stack runs 18.6.

An older server fails as a syntax error rather than a version refusal. Applying the committed plan to
PostgreSQL 14.24 stops at the constraint that carries `NULLS NOT DISTINCT`:

```text
ERROR: syntax error at or near "NULLS" (SQLSTATE 42601) at deploy/plan/0001_init.sql:583
```

Nothing refuses a server older than 15: no check exists yet, and the reason is that none of the three
places that touch a database reads its version. `tools/apply-plan.sh` verifies the plan's digests before
connecting, `check:schema` applies the plan to whatever cluster it is pointed at, and the schema container
applies the same plan the same way — a version refusal would be a new check, not a stronger reading of
these. The first thing that fails on an old server is the DDL above, so this paragraph is where the
requirement is written.

## Tables

| File | Holds |
|---|---|
| `types.sql` | the closed vocabularies: `setting_kind`, `setting_tier`, `account_kind`, `admin_status`, `principal_status`, `actor_identity`, `classroom_role`, `capability`, `audit_operation`, `token_purpose`, `task_status`, `task_verification_status`, `task_checker_kind`, `task_origin_kind`, `locale`, `verdict_status` |
| `authority.sql` | `organisations`, `admin_accounts`, `learner_accounts`, `system_accounts`, `roles`, `role_capabilities`, `admin_roles`, `sessions`, `elevations`, `sign_in_failures`, and their live-row indexes |
| `classrooms.sql` | `classrooms` — the group a submission comparison runs in, named and owned by the administrator who created it — and `classroom_members`, one row per actor with exactly one role, unique per classroom so an actor cannot hold two |
| `comparisons.sql` | `submission_comparisons` — one row per pair of a task version measured at one token window, storing the two counters the score is derived from rather than a rounded ratio, unique per pair and window |
| `audit.sql` | `audit_events` with a kind beside each actor id, and the append-only guard |
| `settings.sql` | `settings`, `settings_meta`, `settings_plans`, `settings_audit` |
| `settings_functions.sql` | the functions the settings triggers need, including `current_actor()` returning kind and id |
| `settings_triggers.sql` | the settings triggers |
| `content.sql` | `topics`, `tasks`, `task_topics`, `task_statements`, `task_examples`, `task_subtasks`, `content_seed`, and the published-row guard |
| `curriculum.sql` | `tracks`, `track_stages`, `stage_tags` |
| `levels.sql` | `levels`, `level_titles`, and the trigger that refuses a partial scale |
| `fields.sql` | `task_types`, `task_field_defs`, `task_field_values`, and the triggers that carry the checks a compiler used to give |
| `model.sql` | `models`, `models_audit` |
| `generation.sql` | `generation_state`, `generation_jobs`, `generation_candidates`, `generation_artefacts`, `generation_specifications`, `generation_solutions`, `generation_programs`, `generation_cases`, `generation_certificates` |
| `progress.sql` | `progress` — what an account has touched, one row per account and task version |
| `submissions.sql` | `submissions` |
| `tokens.sql` | `learner_tokens` |
| `visibility.sql` | `task_visibility` |
| `grants.sql` | role grants, row-level security, and the `PUBLIC` revokes |

`organisations` holds the schools an account can belong to: one row per school, the name unique and
non-blank (`organisations_name_shape`). `learner_accounts.organisation_id` is nullable on purpose — no
organisation is the external case, so a school removed from the list leaves its accounts external rather
than orphaned (`ON DELETE SET NULL`) — and `sign_in_failures` is the counter the lockout ladder reads: one
row per account kind and id, `failures > 0`, so an entry exists only while a failure is live and the ladder
counts from the row rather than from memory.

`task_subtasks` holds a task's groups: position, points (1 to 1000), and a typed narrowing of the task's own
bounds (ADR 0041), where an absent column is the task's value. Its invariant is that a group narrows
something and admits a case — `task_subtasks_narrows_something` and `task_subtasks_admits_a_case` — so a
group that admits no input is refused at the schema rather than by a reader.

`tasks` carries the approval record of a generated task (ADR 0073): `approved_by` names the administrator
who approved it, `approved_at` the moment, `tasks_approval_complete` keeps them both-or-neither, and a
row that still needs approval stays out of the published queries.

`model.sql` holds `models` — one row per provider model, the key sealed before it reaches the column
(`sealed_key` carries the shape core produces) — and `models_audit`, the trail of a model's enable, default
and key changes. The audit row records that the key changed, never the key: it stores the sealed string, so
a reader of the trail cannot read a credential out of it.

The generation pipeline's own records sit beside `generation_jobs`, `generation_candidates` and the
artefacts: `generation_specifications` is the computed limit and its derivation (the answer and oracle
calls distinct), `generation_solutions` is one program per position — position 0 the reference, each
subtask's solution at its subtask's position — each citing the artefact that holds it and carrying the proof
it earned, `generation_programs` is the generator, checker and validator program per job (one row per role,
citing the stored artefact), `generation_cases` is the case set per subtask (one row per position, a case
count above zero), and `generation_certificates` is the verdict record: checks non-empty, evidence an
object, a generated task's certificate naming the job that produced it, and a hand-written task's job link
empty because its task link is what names it. These rows are internal to the pipeline: the api serves the
tasks they produce, never the records themselves, and the generator role holds them without a privilege to
publish or verify — its grants say so by omission.

Note the names: an account is a `learner_accounts`, `admin_accounts` or `system_accounts` row, not a
`principals` row — that table was replaced in `docs/decisions/0016-learner-and-admin-accounts.md`, and
`principal_status` survives only as the learner status vocabulary.

## Invariants

1. **The system account cannot hold a session.** Three independent barriers: its row carries no
   password hash and no address, `sessions` names one account kind and exactly one id column with a
   foreign key per kind, and the sign-in query filters on the kind it serves. Any one of them would do;
   a future code path that forgets the filter still cannot mint one.
2. **A handle carries no colon unless it is the system account.** `system:bootstrap` occupies a namespace a
   human cannot register, so a log line naming it is never confused with an ordinary account.
3. **A value cannot disagree with its kind.** `settings_value_matches_kind` is a single CHECK whose
   nested CASE proves, per branch, that the text is a boolean, an in-range int64, or free text.
4. **The actor comes from the transaction, never from the row.** `SET LOCAL cms.actor_id` is required;
   `current_actor()` raises when it is absent, so an unattributed write is impossible rather than
   merely discouraged.
5. **A secret never leaves unredacted.** The audit trigger replaces the value with `<redacted>` when
   the row's tier is `secret`, and row-level security hides the whole row from `cmslearn_judge`.
6. **A notification carries the version and nothing else.** `pg_notify('cms_settings', version)` — no
   key, no value, so no secret can appear in a payload.
7. **The audit row cannot be forged or altered.** It is written by a `SECURITY DEFINER` trigger while
   the application role holds only `SELECT`; `UPDATE` and `DELETE` are refused by a trigger for the
   owner too.
8. **History outlives the row.** `settings_audit` carries no foreign key to `settings`, and
   `audit_events` none to anything it describes, so deleting a setting or an account leaves the record
   of what happened intact.
9. **A closed account is a tombstone, not a deletion.** `close_account` (`api/src/admin_actions.cpp`) is an
   `UPDATE`: the handle becomes `closed-<id>` and the identifying columns are cleared. The row stays because
   `audit_events`, `settings`, `settings_plans`, `models` and `elevations` reference a learner actor without
   `ON DELETE`, so a delete can fail on the record of what the account did; the children that would cascade —
   `sessions`, `submissions`, `progress`, `learner_tokens` — therefore stay with it. The submitted code is
   kept, not erased, and the `account.close` audit row names the administrator who performed the close. The
   runbook in `docs/infra/single-server.md` states what that means for the retention notice.

## Query layer

`db/include/cms/db/tables.hpp` declares the tables sqlpp23 checks against, and `tools/render-tables.sh`
writes it from `information_schema.columns` on a cluster that has the plan applied — the schema is the
input, so a column cannot go missing quietly. `db/include/cms/db/settings_query.hpp` holds the
statements. Both compile clean under `-Wall -Wextra -Werror`, and `check:db` fails when the committed
header is not what the schema renders.

Three rules that fell out of the library's contract, each learned from a compiler error:

1. A standalone name tag uses `SQLPP_CREATE_NAME_TAG(name)`; the `..._FOR_SQL_AND_CPP` form defines a
   namespace-scope `_sqlpp_name_tag` and therefore cannot appear twice in one namespace.
2. The C++ member name is the macro's **second** argument, so a column is `valueText`, `learnerId`,
   `expiresAt` — the SQL name stays snake_case and only the C++ side is camelCase.
3. `sqlpp::current_timestamp` is not comparable to a column, so "now" is a bound parameter. That is
   also the better contract: the clock becomes an explicit input a test can pin.

Two decisions live in the statement rather than in its caller. The snapshot query reads `tier` instead
of filtering it, because the process holding the snapshot decides which tiers it may carry and a
`secret` value must be dropped before it is ever built in. The session query carries `revokedAt IS
NULL` and the expiry comparison, so a revoked session cannot be resurrected by a forgotten check.

The execution side is `db/`: a CRTP connection over `drogon::orm::DbClient` that serialises a statement
to `$n` placeholders, binds the parameters by the order sqlpp23 walks them, and decodes the driver's
text rows into the types the header declares. `cms::db` stays an interface target so a consumer that
only names a column never inherits Drogon; `cms::db_drogon` is the compiled connector.

It supports `_select` and `_execute` only. Insert, update and prepared statements are deliberately
absent, so attempting one is a compile error rather than a silent no-op, and they arrive with E3, the
first code that needs them.

## Why the two definer functions exist

`settings_write_audit()` and `settings_bump_version()` run with the owner's rights, because the
application must write a setting without being able to write its audit row or set the version counter.
Granting either of those to the application would mean a bug in the service layer could forge history
or force every listener to reload. Both are revoked from `PUBLIC` and reachable only through triggers.
