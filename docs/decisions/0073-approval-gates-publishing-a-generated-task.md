# 0073 Approval gates publishing a generated task

Status: accepted 2569-12-19 · decision by the operator

## What was chosen

A generated task (`origin = 'ai'`) may need an administrator's approval before it can be published. One
operator setting decides when: `tasks.approval_mode` (text, operator tier, hot, default `off`). Its
three values are `off` (no approval), `learner` (only a generated task requested by a learner — that
request path is not built yet, so the value is accepted and reserved and no task qualifies), and `all`
(every generated task). Any other value is refused when the setting is written, naming the three.

The approval is recorded on the task row: `approved_by uuid REFERENCES admin_accounts (id)` and
`approved_at timestamptz`, held together by the `tasks_approval_complete` check (both or neither). An
administrator action guarded by `user:approve` sets both and writes an audit row. Publishing a generated
task that still needs approval is refused, and the shared reader predicate (`servable_task()` and the
submission insert) keeps an unapproved generated task out of the published queries.

## Why

A generated task is a draft a model produced; an operator may want a person to look before a learner
sees it. One switch with three positions lets a site choose no approval, approval only for tasks a learner
asked for, or approval for every generated task, without a schema change per choice. Recording the
approver on the row (rather than only in the audit trail) lets the reader predicate answer "may this
published row be served" from the row itself, the way `verification` already does for the certificate.

## What this changes

- Settings: `tasks.approval_mode` in `docs/settings.md`, the catalogue and
  `core/include/cms/settings_defaults.hpp`; the settings write path refuses a value outside the three.
- Schema: `tasks.approved_by`, `tasks.approved_at` and `tasks_approval_complete` in
  `deploy/schema/content.sql`, with `deploy/plan` re-rendered.
- Api: an `approve_task` admin action (`user:approve`), the publish path's refusal, and the approval
  condition in `servable_task()` and the submission insert.

## What this does not change

A hand-written or imported task (`origin <> 'ai'`) is unaffected. The learner-request path and an
admin-generate on/off switch are not part of this decision and stay deferred.

## What is not built yet

Nothing in the four bullets above is deferred: the switch, the columns, the approval action and the
publish/reader gate land with this record. The `learner` position has no task to act on until the
learner-request path exists.
