import type { Gate } from "../contract.ts";

/// The ADR-link gate: a Supersedes line and its target's status must agree, and a status note must not
/// name a superseding ADR no file carries. Each plant breaks one direction and the check must name it.
export const ADR_LINKS_GATE: Gate = {
  id: "adr-links",
  stage: ["docs/decisions"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-adr-links.ts", "--root", "{root}"],
  },
  cases: [
    {
      name: "the shipped decisions",
      expect: { status: "zero" },
    },
    {
      name: "a Supersedes line with no counterpart",
      plant: [
        {
          kind: "patch",
          path: "docs/decisions/0002-theme-and-auth.md",
          find: "Status: accepted 2026-10-25 · §2 superseded by [0065](0065-an-administrator-owns-the-school-list.md)\n",
          replace: "Status: accepted 2026-10-25\n",
        },
      ],
      expect: { status: "non-zero", message: "0002" },
    },
    {
      name: "a counterpart naming an ADR that is not there",
      plant: [
        {
          kind: "patch",
          path: "docs/decisions/0002-theme-and-auth.md",
          find: "Status: accepted 2026-10-25 · §2 superseded by [0065](0065-an-administrator-owns-the-school-list.md)\n",
          replace: "Status: accepted 2026-10-25 · §2 superseded by [0065](0065-an-administrator-owns-the-school-list.md) · §3 superseded by 0999\n",
        },
      ],
      expect: { status: "non-zero", message: "0999" },
    },
  ],
};
