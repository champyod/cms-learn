import type { Gate } from "../contract.ts";

/// The render gate serves the front page from the real binary and then removes its template to prove the page is
/// rendered rather than cached; the check carries its own falsification, so the runner gate runs it and declares
/// the build it needs.
export const RENDER_GATE: Gate = {
  id: "render",
  needs: ["build/safety/services/api/cms_api", "build/safety/services/bank/cms_seed_content"],
  stage: ["services/api/templates", "content", "deploy", "docs/dependencies.md", "tools", "web"],
  command: {
    command: "bash",
    args: [
      "tools/check-render.sh",
      "{repo}/build/safety/services/api/cms_api",
      "{repo}/build/safety/services/bank/cms_seed_content",
    ],
  },
  cases: [
    {
      name: "the page is rendered and a missing template fails it",
      expect: { status: "zero" },
    },
  ],
};
