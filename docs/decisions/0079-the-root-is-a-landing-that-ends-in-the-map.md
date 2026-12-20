# 0079 — The root is a landing that ends in the map

Status: accepted 2026-12-12 · decision by the operator

## 1. The gap this record settles

`docs/design-decisions.md` row 31 answered what the home page leads with: "the map". The answer took the
root as a tool page — the curriculum rendered as track and stage cards the moment a reader arrives. What
the row never asked is what a first-time reader meets before the tool: nothing in the record named the
root as the page that orients a stranger to what the site is. The reference the operator gave is the
TOI22 hub (`https://www.toi22sut.com/`), whose root is a landing — a hero that names the event, two calls
to action, an orientation section — with the actual content a link away, Thai first. This record settles
row 31 as its new answer.

## 2. The decision

| What | The rule |
|---|---|
| the root | a landing page at `/` |
| what it leads with | a hero that names the product and says who it is for, in Thai and in English |
| the calls to action | two: into the task bank, and down to the map |
| what stays on the root | the curriculum map, below the landing, carried by the same address |
| where the map is anchored | `id="curriculum"`, and the header's curriculum link points at that anchor, so the shell's three plain links (row 30) stay exactly three |

The landing ends where the tool begins: a reader who wants no pitch scrolls past it, and a reader who
follows the second call to action arrives at the map the old answer led with. Nothing about the map
itself changes in this record — it is relocated below the hero, not redesigned by it.

## 3. What the landing borrows from the reference

The TOI22 root earns its shape from three moves, and the record takes the shape, not the styling:

1. **One page serves two readers.** The stranger gets orientation; the returning learner gets the tool
   on the same address. No separate marketing site, no `/about` the content model would have to own.
2. **The hero names the thing before showing it.** A cover image is foreign to the recorded era
   (row 4, terminal / early computing); the product is a place where code is written and judged, so the
   hero states that in words and shows a fragment of the thing itself rather than a photograph.
3. **Thai is the default voice of the pitch.** Every landing sentence is authored in Thai and English
   together (ADR 0039: English is the main language; every other language is added and written
   natively), and the locale the page renders in follows the one `choose_locale` already picks.

## 4. What this record does not decide

- **The component treatment of the landing.** Which stylesheet library the hero and the cards use is a
  component-layer question; the landing migrates its own components when it is built, and every other
  page keeps its existing treatment until its own row moves it.
- **The locale address.** Row 62 records a path prefix per locale; the landing ships behind the current
  `?lang=` mechanism until that row is implemented. Building the landing does not implement row 62.
- **Row 30.** The navigation stays three plain links. The landing is not a fifth destination; it is the
  address the first link already points at.

## 5. What was rejected

- **Keeping the root as the bare map.** The tool page answers a returning learner and answers a stranger
  with nothing: the pitch, the entry path and the vocabulary a first visit needs all live in the
  learner's head, and the record does not work for someone who has none of them.
- **A landing at a separate address.** A `/welcome` splits the two readers across two pages, and the
  deeper address becomes the one a bookmark names — the landing would decay into a page nobody sees.
- **The map without a landing.** The same failure as the status quo, restated as content: orientation
  prose bolted above the cards is a landing that has not decided to be one.
