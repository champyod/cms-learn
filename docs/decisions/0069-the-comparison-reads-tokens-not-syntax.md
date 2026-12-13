# 0069 The comparison reads tokens, not syntax

Status: accepted 2569-12-13 · decision by the operator

## What was chosen

A submission is read by a tokenizer in `core/src/code_tokens.cpp`: comments and spacing are dropped, every
identifier, keyword, number, string, character literal and punctuation mark becomes one token, and a raw
string is one token whatever its delimiter. No syntax tree is built and no dialect is declared, so the
reader answers for every standard the judge accepts — `gnu++17`, `c++17`, `gnu++20`, `c++20`.

The comparison that consumes it erases identifier text, keeps keywords and operators, and hashes sliding
windows of *k* tokens. A shared long run of windows is the suspicion; the labelled corpus decides the
threshold; the classroom's owner decides what a suspicion means.

## Why

The deciding criterion was the failure mode, not precision.

- A tokenizer fails only on bytes that are not C++ at all, which the judge has already refused to compile.
- A parser fails on valid code it cannot parse, and a failed parse reads as a suspicious pair — the false
  positive the feature exists to avoid.
- libclang was rejected for three concrete reasons: stored submissions are fragments that need a prelude
  to parse at all; its coverage follows the Clang version in the image rather than the four standards the
  judge declares; and Clang lives in `deploy/runner/Dockerfile` and in no service image, so using it would
  make a production comparison depend on a build image.
- tree-sitter-cpp was rejected because its error nodes produce a partial tree that looks like a result,
  and it would add a vendored dependency with its licence, digest and build step.

## What this changes

- a submission becomes a token list the comparison can hash, with no compile step of its own;
- an unrecognised byte still becomes a one-character token, so the reader has no error path;
- the keyword list is a closed set beside the reader, so a name is fixed text only when it is spelled as
  one.

## What it does not change

- the judge's verdict: the comparison runs after it and never writes one;
- the stored rows: nothing new is persisted beyond what the comparison step adds;
- the false-positive question: the threshold is still the corpus's business (T8.2), not the reader's.

## What is not built yet

The comparison itself, the review route and the corpus. This record fixes the reader; each of those lands
as its own step with its own gate.
