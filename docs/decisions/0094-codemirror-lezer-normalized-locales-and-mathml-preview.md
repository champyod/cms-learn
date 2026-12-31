# 0094 CodeMirror 6 Lezer editor, normalized translations, and Markdown/MathML preview

Status: accepted · Supersedes: ADR 0076, ADR 0079

(Partially supersedes ADR 0076 custom editor highlighter and ADR 0079 fixed `en`/`th` task statement columns; ADR 0089 separately amends ADR 0076 SSE transport.)

## Context

Three frontend and content-model gaps affect students and authors today:
1. **Broken syntax highlighting & editor basics**: `proto/cms/v1/bank.proto`, `deploy/nsjail/languages.json`, and `services/gateway/src/components.cpp` emit canonical language tokens (`c17`, `cpp11`..`cpp23`, `python3_cpython`, `python3_pypy`, `java_lts`, `rust`). `web/island/languages.ts` maps only `{cpp, c, python, java, rust}`, leaving **9 of 10 production languages** unhighlighted. `web/island/editor.ts` also omits `@codemirror/commands` (no undo/redo, Tab indent, or bracket matching), resets block-comment state at viewport top, and breaks Rust lifetimes (`'a`), while `package.json` carries unused `react`/`react-dom`.
2. **2-column schema lock-in vs 486-locale content model**: `content/locales.json` declares 486 locales, yet `services/bank/migrations/0001_init.sql` (and its immutability triggers) plus `proto/cms/v1/common.proto` hardcode `*_en`/`*_th`. Meanwhile all UI chrome strings in `services/gateway` and `web/public/verdict.js` are hardcoded English literals.
3. **Missing authoring preview & ghost `0090` claims**: `services/gateway` has no authoring/preview route even though `deploy/Caddyfile` exempts `/api/v1/tasks/*/statement`. Historical `CLAIMS.md` rows reference an unmerged `0090-preview-studio-and-verified-locale-ui.md` (`typst.cpp`, `pages_studio.cpp`) that does not exist on `main`.

## Decision

1. **Official CodeMirror 6 Lezer grammars**:
   - Replace the hand-rolled `web/island/languages.ts` lexer with official `@codemirror/lang-cpp`, `@codemirror/lang-python`, `@codemirror/lang-java`, `@codemirror/lang-rust`, `@codemirror/commands` (`history`, `defaultKeymap`, `indentWithTab`), and `@codemirror/language` (`bracketMatching`), resolved via a single canonical alias table matching `deploy/nsjail/languages.json`.
   - Keep the progressive-enhancement `<textarea>` fallback and strict CSP (`style-src 'self'`), and remove unused `react`/`react-dom` from `package.json`.
2. **Normalized content translations + compiled EN/TH UI chrome catalog**:
   - Normalize `cms_bank` task translations into `task_revision_translations(task_id, task_version, locale_tag, title, statement_html)` with additive BCP-47 `string locale_tag` fields on `proto/cms/v1/bank.proto` (`GetTaskRequest`, `ListTasksRequest`, `TaskSummary.titles`, `UpsertDraftRevisionRequest.translations`) so adding a 3rd content locale requires zero schema, trigger, or proto migration.
   - Ship a compiled EN/TH UI chrome message catalog across `services/gateway` and `verdict.js` (verified locale dictionaries only — never claiming 486 UI translations).
3. **Server-side Markdown/LaTeX -> sanitized Native MathML preview (`PreviewStatement`)**:
   - Add an HTMX-backed `PreviewStatement` RPC on `BankService` converting Markdown + LaTeX math (matching the generator's Markdown output) into sanitized Native MathML (`mathml_sanitizer`, zero inline styles) returned as `TrustedHtml`, and close out the unmerged ghost `0090` Typst studio claims in favor of this ADR.

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Browser (Student / Teacher)
    participant UI as HTMX + CodeMirror 6 Lezer
  end
  box Gateway (Drogon BFF)
    participant GW as cms-gateway (EN/TH UI Catalog)
  end
  box Bank Service (cms_bank)
    participant Bank as cms-bank (Translations + MathML Sanitizer)
  end

  UI->>GW: GET /tasks/two-sum?lang=th (selects language=cpp20)
  GW->>Bank: GetTask(locale_tag="th") -> task_revision_translations
  Bank-->>GW: Sanitized Native MathML + canonical language_tokens
  GW-->>UI: Thai UI chrome + CodeMirror 6 Lezer (cpp20 -> lang-cpp, undo/Tab/brackets)
  UI->>GW: HTMX POST /api/v1/tasks/:id/statement/preview (Markdown + LaTeX)
  GW->>Bank: PreviewStatement(markdown_source, locale_tag)
  Bank-->>GW: Sanitized Native MathML (zero inline style)
  GW-->>UI: TrustedHtml fragment under strict CSP
```

## Rejected Options

- **Option B — Full Typst Preview Studio (unmerged `0090`)**: adds publication-grade typesetting, rejected because it pins and sandboxes a Typst compiler binary on the authoring path and diverges from the generator's Markdown statement syntax.
- **Option C — Patch custom regex lexer + keep `*_en`/`*_th` columns + no in-app preview**: smallest short-term change, rejected because it keeps hand-rolled lexer bugs, locks immutable triggers to two locales, and leaves teachers without live MathML preview.

## Flip Conditions

- Flips to Typst Preview Studio if authoring teams explicitly adopt Typst over Markdown + LaTeX math and accept pinning and sandboxing the Typst binary.
- Flips to fixed `*_en`/`*_th` columns only if the platform commits permanently to English and Thai content with no 3rd locale planned.
