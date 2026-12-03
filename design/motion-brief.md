# Motion, before a level is chosen

A level is meaningless until the surfaces that may move and the time each one may
take are named. This note names them from the record and from the published guidance,
so the choice is between levels, not between moods.

## What failed in the last attempt

The preview drew one page and one label per level. It did not show motion at all —
a still cannot — and it carried text that belonged to no decision. Motion has to be
seen, and each surface has its own budget, so the record needs the surfaces listed
before any level is picked.

## The surfaces that can move, and what each one is for

Motion is only allowed where it answers a question the reader already has. Anything
else is decoration and is not a candidate.

| Surface | The event | What motion is for | Budget |
|---|---|---|---|
| Floating Submit | pointer down, key press | confirm the press landed before the request returns | 100–150 ms, no delay |
| Focus ring | keyboard tab | show where the keyboard is, immediately | 0 ms — a focus ring must never animate in |
| Split divider | drag | follow the pointer exactly | 0 ms — a drag that eases feels disconnected from the hand |
| Verdict arriving | the run finishes | say that the pane changed, without making the learner wait | 150–250 ms, once, and never per test |
| Verdict row opening | row clicked | show where the detail came from | 120–200 ms, or none if it shifts rows below |
| Loading skeleton | waiting for rows | say the page is working, not frozen | continuous, and never a shimmer on the text |
| Pane collapse or expand | collapse control | show where the pane went | 150–250 ms |
| Celebration | a task accepted | mark the peak, once | 400–1200 ms, and only on an accepted submission |

## The rules that hold whatever the level is

1. **A response to the pointer is faster than a change of layout.** Anything under the
   hand answers in 100–150 ms; anything that moves a region may take 200–250 ms. A press
   answered in 250 ms reads as a lag, and a panel arriving in 100 ms reads as a jump.
2. **A focus ring never animates.** The keyboard user must see the focus before they
   decide anything else; a fade on it is a delay on the one thing that has none.
3. **A drag is not eased.** The divider follows the pointer with no transition, because
   any easing makes the drag feel detached from the hand.
4. **Nothing animates that the reader did not cause, except one arrival.** The verdict is
   the single exception: it arrives on its own, and its motion is the only way the pane
   says so.
5. **Reduced motion is not a lesser level.** Under `prefers-reduced-motion: reduce` the
   page keeps every state change and removes every transition, so a learner who asked
   for calm loses no information, only the movement.
6. **Print has no motion at all**, and the page must be complete when printed.
7. **Motion never delays information.** No animation may be required for content to be
   readable, and no motion may run while the reader is waiting on it.

## Why the levels are not the same across surfaces

The four levels in the record are not one duration applied everywhere — they are a
decision about how many of these surfaces are allowed to move, and each surface keeps
its own budget:

- **None** — no transition anywhere; focus, press, verdict and drag all change instantly.
- **Micro only** — the pointer surfaces move within their budget; layout surfaces stay
  instant, so nothing the reader is reading shifts.
- **Standard** — adds the layout surfaces: pane collapse, row opening, verdict arrival.
- **Expressive** — adds character: a staggered list on arrival and a one-time celebration
  on an accepted submission.

## What is still open

- Which level the product takes: that is the decision, and it is not made here.
- Whether the celebration exists at all, which belongs to the verdict and is not decided.
- The exact numbers above are the published ranges for interface feedback; the record
  will quote the range it uses once a level is picked, so the tokens can carry it.
