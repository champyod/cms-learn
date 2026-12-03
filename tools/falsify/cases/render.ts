import type { Gate } from "../contract.ts";

/// The render gate serves the front page from the real binary and then removes its template to prove the page is
/// rendered rather than cached; the check carries its own falsification, so the runner gate runs it and declares
/// the build it needs.
export const RENDER_GATE: Gate = {
  id: "render",
  needs: ["build/safety/api/cms_api", "build/safety/bank/cms_seed_content"],
  stage: ["api/templates", "bank", "content", "deploy", "docs/dependencies.md", "tools", "web"],
  command: {
    command: "bash",
    args: [
      "tools/check-render.sh",
      "{repo}/build/safety/api/cms_api",
      "{repo}/build/safety/bank/cms_seed_content",
    ],
  },
  cases: [
    {
      name: "the page is rendered and a missing template fails it",
      expect: { status: "zero" },
    },
  ],
};
