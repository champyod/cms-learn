# 0068 A classroom is the group a comparison runs in

Status: accepted 2569-12-13 · decision by the operator

## What was chosen

A classroom is a group of members with no school above it. `classrooms` holds the name, the administrator
who created it and the moment; `classroom_members` holds one row per actor with a role of `owner`,
`teacher` or `learner`.

Membership is many-to-many: a learner may sit in two classrooms. The role's capabilities live in code and
are read in one place — owner: `user:write`, `user:approve`, `submission:read`, `content:read`,
`content:write`; teacher: `user:approve`, `submission:read`, `content:read`; learner: none by role. An
actor's effective capabilities are its site-wide roles plus the capabilities of its role in the classroom
an action names. An action that names no classroom falls back to site-wide only, so a forgotten scope
denies rather than leaks.

## Why

- The boundary a comparison needs is the group a teacher works with, and a suspicion needs an adjudicator.
  A classroom supplies both, and its owner is the adjudicator without a fourth account kind: an
  administrator holding `owner` decides.
- A school above the classroom was rejected: `learner_accounts.organisation_id` holds one value per
  learner, so a learner could not sit in two classes, and the school column would have to be re-decided for
  a feature that never needed it.
- A fourth account kind was rejected: `actor_identity`, the three grantor columns of `elevations` and every
  audit row name three kinds. A fourth ripples through all of them to do what an administrator with a role
  already does.

## What this changes

- a classroom exists as a row, created by an administrator and renamed or handed on by its owner;
- membership names exactly one actor, so no reader has to guess which account table an id came from;
- one actor holds at most one role in one classroom, enforced by two partial unique indexes;
- an owner cannot leave a classroom that has no second owner: the action layer refuses by name, because the
  check spans rows and the schema cannot state it.

## What it does not change

- `organisation_id` stays on `learner_accounts` as profile data and as the external marking; it is no longer
  the comparison boundary;
- site-wide capabilities keep their meaning, and the system account keeps every one of them;
- submissions, verdicts, the judge and the task bank are untouched.

## What is not built yet

The mapping from a classroom role to its capability set, the create/hand-on/admit actions and the review
route that lists a classroom's pairs. This record fixes the shape; each of those lands as its own step with
its own gate.
