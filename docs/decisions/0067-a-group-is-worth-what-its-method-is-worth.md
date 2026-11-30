# 0067 A group is worth what its method is worth

## What was chosen

The points a group carries are **derived**, not typed. A plan states which cost class of method earns each
group, and the points follow from a weight table in `content/scoring.json`: the weights of the groups a task
actually has are normalised so they add up to 100, and the remainder of integer rounding goes to the
strongest group.

`content/scoring.json` maps each cost class to a weight, rising as the method gets cheaper:

```
2^n 1   n^3 2   n^2 log n 3   n^2 4   n log^2 n 5
n sqrt n 6   n log n 7   n 8   log n 9   1 10
```

## Why

Three candidates were compared.

| Way | What it gives | Why it was rejected or chosen |
|---|---|---|
| weights in content, points derived (chosen) | a score that follows the method, adjustable without code | chosen: one number decides the shape and it lives beside the other content |
| points typed by the plan | a score the model chose per task | rejected: the plan would decide a student's marks with no rule a reader can check |
| fixed points per class | a score that follows the method | rejected: a task with two groups and a task with five cannot both sum to 100 from fixed values |

## What it produces, measured by the tests

| Groups | Weights | Points | A method that solves the first groups earns |
|---|---|---|---|
| one, `n` | 8 | 100 | 100, the whole task |
| two, `2^n` and `n` | 1, 8 | 11, 89 | 11 for the weak method, 100 after the strong one |
| three, `2^n`, `n^2`, `n` | 1, 4, 8 | 8, 31, 61 | 8, then 39, then 100 |
| four, `2^n`, `n^2`, `n log n`, `n` | 1, 4, 7, 8 | 5, 20, 35, 40 | 5, 25, 60, 100 |

The shape the operator asked for holds in each row: the weakest method earns very little, a middle method
stays below 50, a strong one passes 50, and the cheapest method that also survives the edges earns 100.

## What this changes

- a group carries the cost class its solver must have, instead of a typed number;
- the specification derives the points from that class and the weights in content;
- a group whose class is missing is refused by name;
- the class is read through the same normalisation the limit derivation uses, so `O(n)` and `n` are one
  key rather than two spellings of the same class.

## What it does not change

- the points still add up to exactly 100, which the partition rule already enforced;
- the content gate still decides whether the weight table is legal;
- no method's *speed on this machine* is proved here: the class is the claim, and the run measures the
  number separately.
