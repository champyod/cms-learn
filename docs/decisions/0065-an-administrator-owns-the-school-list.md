# 0065 — An administrator owns the school list, and absence is external

**Status:** accepted · **Date:** 2026-11-29 · **Decides:** the storage half of F-051
**Supersedes:** ADR 0002 §2, the sentence "The known-organisation list is a settings row, not a code
constant."

## Context

F-051 promises that a learner's account records the organisation they belong to and that an account
outside a known organisation is **marked external, never refused** — the school stays open to outsiders.
ADR 0002 §2 decided the mechanism in a sentence: the known-organisation list would be **a settings row**,
and the mark would be derived from it. Nothing was built, and the sentence has been the only thing
saying where the list lives.

The owner has now chosen the shape after comparing the options, and it is a table an administrator owns.
The settings-row idea cannot carry the promise: a setting holds one value, and the list is a growing set
of schools that an administrator adds at runtime. Storing it as one text value means every reader parses
it, no school has an identity an account can reference, and adding a school becomes an edit to a value
the whole catalogue describes rather than an act an administrator performs. A row per school gives the
list identity, lets the signup form offer it in a dropdown from the same rows, and lets an account
reference exactly one of them.

## The decision

**`organisations` is a table, one row per school, written by administrators.** `learner_accounts` carries
a nullable `organisation_id` foreign key into it.

Three consequences are the decision:

1. **Absence is the external case.** A learner with no `organisation_id` is external. There is no boolean
   column, no second table and no reserved organisation name: one fact, one mechanism, and the absence is
   what a teacher's query reads (`organisation_id IS NULL`) rather than a flag that can disagree with the
   list.
2. **The list is data an administrator writes.** A row is added through an administrator action, not a
   migration, and the next render of the signup form offers it. The grant follows the account tables'
   pattern — `SELECT`, `INSERT`, `UPDATE` to `cmslearn_app` — and introduces no role.
3. **Removing a school externalises its accounts rather than orphaning them.** The key is
   `ON DELETE SET NULL`, so a future removal leaves the members external, which is the stated absence
   again. Deleting a school is not granted to the service: the list is administrative data, and the
   cascade is the semantics if it ever happens, not the promise that it will.

## What this replaces, and why

ADR 0002 §2's sentence — *"The known-organisation list is a settings row, not a code constant, and it
decides the mark only."* — is replaced by this decision. The owner changed their mind because the
comparison of the two mechanisms came out against the settings row on the three things F-051 needs:
runtime addition by an administrator, an identity an account can reference, and one source the signup
form and a teacher's filter both read. A settings row satisfies none of them; a table satisfies all three.

## Rejected

**A settings row holding the list** (ADR 0002 §2). Adding a school would be a settings write of a value
whose only reader is a parser; nothing would carry the school's identity, and every consumer would
re-derive the list from text.

**An `external` boolean or a reserved organisation name.** Both state the same fact a second time
beside the foreign key, and two mechanisms for one meaning is exactly how they drift: an account can be
"external" by flag while referencing a school, or reference the reserved row by name while a rename
breaks its readers.

## Consequences

- F-051's storage now exists: the table, the nullable reference and the grant. What is still missing is
  the signup field that records the choice, the administrator action and page that add a school, and the
  live cases that prove the round trip; those come in the following steps of the same feature.
- The signup form's dropdown reads `organisations` rows, so a newly added school appears on the next
  render without a rebuild or a deploy.
- A teacher's view can separate the two populations with one predicate — `organisation_id IS NULL`
  for external, `JOIN organisations` for members — and neither is a guess about a flag.
