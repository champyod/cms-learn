# 0065 — The visual direction comes from the decision record

Status: accepted in part; supersedes §1 of 0002 where the record has decided, and leaves the rest open

## What this replaces

`0002-theme-and-auth.md` §1 described one monospace family, a near-black olive ground, a single
status-green accent, a 2px radius and no shadows. The operator has since decided the frontend's visual
space directly, one dimension at a time, and the record in `design/answers.json` contradicts that
paragraph on every clause. This decision states what the record now says and keeps the account model of
0002 untouched.

## What the record decides

| Aspect | Record | Dimension |
|---|---|---|
| Ground | warm black `#141210`, ink `#ece5da` | ground (7) |
| Accent | emerald `#10b981`, one accent plus the semantic set | accent (8), accent-count (9) |
| Dark set | ink and emerald, kept as recorded | scheme (10) |
| Light set | authored for its own ground: accent `#086043`, status `#3e5d00` / `#635400` / `#ad0000` / `#0054a2`, every value 7.03:1 or better | light-set (11) |
| Status | conventional hue with a glyph beside it, never colour alone | status (12) |
| Contrast | WCAG AAA: 7:1 for text, 4.5:1 for large text | contrast (13) |
| Themes | both, following the OS | theme (14) |
| Families | three — display, text and code | pairing (16) |
| Display face | Trirong, a Thai and Latin serif, for titles only | display-face (19) |
| Text faces | Inter for Latin, Prompt for Thai | latin-face (17), thai-face (18) |
| Scale and base | 1.333 ratio on a 16 px base | scale (20), base-size (21) |
| Measure | full column width, no prose cap | measure (22) |
| Rank | size, weight, ink and space; one rule per section | hierarchy (23) |
| Numerals | mono digits with the slashed zero Commit Mono draws | numerals (24) |
| Code in prose | the code face on a tint | code-face (25) |
| Shell | a split pane on a task page only; bar plus column elsewhere | shell (26), width (27) |
| Density | dense lists, airy statements | density (29) |
| Navigation | three plain links, search at the right before the language control | nav-ia (30), header-info (68) |

Two consequences follow and are part of this decision:

1. **`0002` §1 as written is superseded.** Its typographic rules that remain true are the ones about
   Thai, and they stay in the token layer: no hierarchical capitals, no synthesised italic, body
   line-height never below 1.45, and the mono face never subset by `unicode-range`.
2. **The record is the source, not this file.** When the two disagree, the record wins and this file is
   wrong.

## What is still open

The radius (34), elevation (35) and texture (36) dimensions are unanswered, and so are the component,
task-page, motion, access and information layers. `design/HANDOFF.md` carries the current count and the
closing work.

## Consequences

- `web/tokens.css` must be rebuilt from the record, not retyped. The Vite preview applies the record's
  values to the real pages at dev-server time (`design/answers.json` read in `design/main.tsx`); the
  final token-file write is a reviewed step done by hand from the record, since the derivation tool
  that once lived in `design/review/` was removed with it.
- The record's muted-tone answer (`#ada395` at 7.52:1) settled the one clause that broke the recorded
  7:1 floor; the light face was authored for its own ground in the same answer set.
