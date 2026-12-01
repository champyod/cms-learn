# 0066 — A dimension owns the role that is its subject

Status: accepted 2026-11-30

## The problem

The record states several roles more than once. Each dimension that had to show something showed its
own values, so the same role arrives with two different values and a build reading only the record gets
two answers:

| Role | Owning dimension | Demonstrated by another |
|---|---|---|
| dark ground | `ground` = #141210 | `scheme` = #12140f |
| dark ink | `ground` = #ece5da | `scheme` = #e6ead9 |
| light accent | `light-set` = #086043 | `scheme` = #0a7d57 |
| corner radius | `radius` = 2px | `elevation` = 2px |
| border tone | `surface-ramp` = #373430 | `muted-tone` = #8c8271 |

## The rule

**A dimension whose whole subject is one role owns it. A dimension that had to show a value to make its
point does not.**

Read off the catalogue rather than chosen: `ground` is titled "The ground" and its scope is the base
surface; `light-set` exists because the pair could not author the light face; `radius` is titled "Corner
radius" and `elevation` merely draws a box with corners. The generator follows this rule already — it
emits `bg = #141210`, `text = #ece5da` and `light-accent = #086043` from the owners.

## When the floor decides a role instead

`scheme`'s light accent #0a7d57 measures **4.82:1** on the light ground and fails the recorded 7:1;
`light-set`'s #086043 measures **7.12:1**. Ownership and the floor agree there, which is worth stating
because an exception that happens to agree is not evidence that the rule is optional.

## Consequences

- A demonstration value never becomes a decision, and a build session has one answer per role.
- The rule is prose, not a gate: the consistency checker that once enforced it lived in
  `design/review/` and was removed with the tool. A build reading the record applies the ownership
  table above when two dimensions state one role.
- Adding a dimension that restates a role already owned is not a conflict; it is a demonstration, and
  it is recorded as one beside the answers it demonstrates.
