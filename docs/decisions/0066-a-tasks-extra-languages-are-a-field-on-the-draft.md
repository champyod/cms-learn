# 0066 A task's extra languages are a field on the draft

## What was chosen

A task declares the languages it is written in as a `languages` field: a comma-separated list of tags
from `content/locales.json`. English is required by the generation step that already enforces it
(`generator/src/statement.cpp:440`), and every other tag is whatever the operator typed. The generation
step writes the statement in each declared language.

## Why

Three candidates were compared.

| Way | What it gives | Why it was rejected or chosen |
|---|---|---|
| a field of tags (chosen) | the tags a task publishes in, with no prose | chosen: nothing exists until generation writes it |
| a statement row per language with a stub body | the tags, plus a body to replace later | rejected: the sixth invariant forbids fallback content, and a stub is prose that exists before anything wrote it, one publish away from being read as real |
| a `choice` field listing the languages | the same tags with a picker | rejected: the list would restate `content/locales.json`, and a second copy of the languages is a second source of truth |

The tag is validated by the step that reads it against `content/locales.json`, so a typo fails loudly
at generation naming the tag, rather than being stored as if it were a language.

## What it changes

- the `batch` task type declares one more field, at position 8, not required;
- the generator reads it, and writes one statement per declared tag;
- a draft that declares no languages keeps today's behaviour: the statement rows on the draft decide.

## What it does not change

- English is not made optional, and no language is named in the binary: the tags come from the
  operator and the names from the content;
- a task's statement rows are still what a shipped content task uses, so the content path is untouched.
