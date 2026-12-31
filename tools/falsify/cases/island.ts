import type { Gate } from "../contract.ts";

/// The editor island must keep the submission form usable without JavaScript, and its bundle must match
/// the source. The shell falsifier owns the rendered-page and bundle mutations; this gate stages its tree.
export const ISLAND_GATE: Gate = {
  id: "island",
  needs: ["build/safety/services/gateway/cms_gateway_solver_html"],
  stage: ["web", "tools"],
  link: ["build/safety", "node_modules"],
  command: { command: "bash", args: ["tools/falsify-island-gate.sh"] },
  cases: [
    {
      name: "island-fallback",
      expect: { status: "zero" },
    },
  ],
};
