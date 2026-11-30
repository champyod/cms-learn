# 0067 — The templates are output, not source

Status: accepted 2026-11-30

## The rule

`design/pages/*.tsx` is the source of the markup the engine ships. `api/templates/*.html` is generated from
it by `tools/port-templates.ts` and is never edited by hand.

```bash
bun run tools/port-templates.ts          # write the templates
bun run tools/port-templates.ts --check  # refuse a template the components no longer produce
bun run check:registry                   # refuse a template with no page behind it
```

## Why

A template edited by hand is a second source of truth for the same markup: the component and the file
drift, and the drift is invisible until someone renders a page and sees yesterday's design. The check
mode turns that into a failure that names the page, and the registry gate turns a deleted or renamed
component into a failure rather than a stale template still serving the old markup.

## How a decision reaches the product

Four recorded decisions are already in the product this way — the three-link bar with its search field,
the bank as a table, the split task page and the account menu. Each was made by editing the component
and regenerating all eleven templates. The sequence is always the same: change the page, port, then run
the registry gate, the content gate and the template comparison. No template file is opened in an
editor.

## Consequences

- A design change that is not in `design/pages` does not exist; changing `api/templates` alone is a defect.
- A page component and its template are one artefact in two forms, and only the component is authored.
- The comparison is byte-exact, so a template that differs by one attribute fails; regenerating is always
  cheaper than reconciling.
