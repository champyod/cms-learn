# 0076 Drogon typed HTML, `/api/v1`, and pre-rendered Native MathML UX

Status: accepted · partially superseded by 0089, 0094

## Context

Runtime template engines (Inja) defer escaping errors to runtime, while client-side math renderers
(MathJax/KaTeX JS bundles) ship heavy payloads and often require `'unsafe-inline'` styles that weaken
Content Security Policy. Thai learners also require strict typography and reliable IME behavior inside
the code editor on desktop and mobile.

## Decision

Implement `gateway` on Drogon HTTP with a thin async coroutine bridge to gRPC clients and NATS
JetStream consumers, serving both SSR HTML + HTMX + SSE + focused JS islands and a versioned
`/api/v1` JSON/SSE API.

- Replace runtime Inja templates with typed compile-time auto-escaping C++26 HTML components.
  `TrustedHtml` is allowed exclusively for pre-sanitized task statement HTML/MathML fragments.
- Render mathematical expressions ahead of time into sanitized Native MathML (`<math>`) with zero
  inline `style=` attributes, enforcing strict `script-src 'self'; style-src 'self'` CSP headers.
- Ship a focused multi-language CodeMirror 6 island (~70 KB gzipped, Thai IME and mobile safe) with a
  plain `<textarea>` fallback.
- Keep `web/tokens.css` as the single design token source and enforce Thai typography invariants
  (body line-height >= 1.45, no uppercase-as-hierarchy, no italic synthesis, mono font never subset by
  `unicode-range`).

```mermaid
sequenceDiagram
  autonumber
  participant Browser as Browser
  participant GW as gateway (Drogon)
  participant Bank as bank (gRPC)

  Browser->>GW: GET /tasks/two-sum (HX-Request or full load)
  GW->>Bank: GetTask (locale=th)
  Bank-->>GW: TaskDetail (sanitized Native MathML)
  GW->>GW: Compose typed C++26 HTML (auto-escaped)
  GW-->>Browser: HTML + strict CSP (no unsafe-inline)
```

## Rejected Alternatives

- **Full SPA framework (React/Next)**: adds a second runtime server or heavy JS bundle, degrades
  low-end mobile startup, and duplicates validation logic already owned by C++26.
- **Keep runtime Inja templates**: risks unescaped variable interpolation bugs and lacks compile-time
  component signature checking.
- **Client-side KaTeX/MathJax runtime**: adds layout shift, inline styles, and larger JS payloads.

## Flip Conditions

- Target browsers drop baseline Native MathML layout quality needed for Olympiad formulas.
- Interactive client-side features grow beyond focused islands and require shared client state routing.

## Consequences

- XSS regressions from raw string interpolation become compile-time type errors.
- Pages load fast on school networks with strict CSP and full Thai IME compatibility.
