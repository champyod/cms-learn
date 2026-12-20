# 0071 A function task declares its signature and the judge generates the driver

Status: accepted 2569-12-14 · decision by the operator

## What was chosen

A task may be *function-style*: its row carries a signature — a function name, one to ten parameters with a
base type (`int`, `long`, `double`, `bool`, `string`) and up to two array dimensions, and a return type of
the same shape. The judge composes the contestant's source with a per-language driver generated from that
signature: the driver parses the case's arguments from its input, calls the contestant's function or
`Solution` method, and prints the return value after a marker line so anything the contestant printed before
it is ignored. The case passes when the value equals the expected value — integers exactly, doubles within
`1e-5` relative and absolute, lists element by element, booleans and strings by equality — never when the
text matches.

## Why

A function-style task is one sentence of contestant work and one contract between three parties: the
statement a teacher writes, the starter code the contestant edits, and the driver that calls it. Without
the signature as data, those three drift — the starter says `vector<int> twoSum(...)` and the driver calls
`two_sum`, and every submission fails to compile for a reason the contestant cannot see. Three independent
judges converged on the same shape: `infom4th-cp` keeps a JSON signature (`functionName`, `params`, `return
Type`), validates every name against each language's keywords, generates a driver per language and compares
values with `math.isclose(rel_tol=1e-5, abs_tol=1e-5)`; JudgeKit generates a per-language harness and starter
stub from a typed signature; acodeaday and onlinecompiler.io both keep a driver of their own with a
`##CODE##` substitution point. The value comparison is what makes the pattern honest: a driver that echoed
the contestant's text would pass a program that printed the right characters for the wrong reason.

## What this changes

Four steps, each with its own gate:

1. **Schema** — a `function_signature` column on the task draft, validated when the draft is saved: names
   against every keyword list the judge's compilers accept, types against the supported base and dimension
   set, and a refusal by name when either is wrong.
2. **Judge** — `wrap_source(language, source, signature, marker)` and value comparison in `judge/src/`, one
   driver per language the judge already compiles, so a language without a driver refuses the task at
   publish time rather than the contestant at submit time.
3. **Statement** — the statement step emits starter code generated from the same signature, so the code the
   contestant edits and the driver that calls it cannot disagree.
4. **Proof** — a planted correct function passes every case; a function correct only on the visible cases
   fails a hidden one; a function that prints the answer before the marker and returns garbage is still
   refused, because the comparison reads only the value after the marker.

## What it does not change

A standard task keeps its stdin/stdout contract and needs no signature; the column is absent for it. The
token comparison, the testlib checker path and the interactive path are untouched.

## What is not built yet

The four steps above, and two parameter shapes they leave out: trees and linked lists as parameter types
(the pattern the LeetCode-style judges add on top) and per-language starter templates beyond the signature.
Until the judge step lands, a draft cannot declare a signature, and the registry row that promises
function-style tasks cites this decision rather than a gate.
