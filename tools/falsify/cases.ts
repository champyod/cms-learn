import type { Gate } from "./contract.ts";
import { ALGO_LEAK_GATE } from "./cases/algo_leak.ts";
import { BRIEF_LEAK_GATE } from "./cases/brief_leak.ts";
import { ADR_LINKS_GATE } from "./cases/adr_links.ts";
import { SCHEMA_DOC_GATE } from "./cases/schema_doc.ts";
import { CI_DISK_GATE } from "./cases/ci_disk.ts";
import { CI_PARITY_GATE } from "./cases/ci_parity.ts";
import { CLAIM_GATE } from "./cases/claim.ts";
import { CONTENT_GATE } from "./cases/content.ts";
import { DEPLOY_GATE } from "./cases/deploy.ts";
import { DOC_COUNTS_GATE } from "./cases/doc_counts.ts";
import { FEATURE_GATES_GATE } from "./cases/feature_gates.ts";
import { OBJECTS_GATE } from "./cases/objects.ts";
import { PIPELINE_GATE } from "./cases/pipeline.ts";
import { ISOLATION_GATE } from "./cases/isolation.ts";
import { JUDGE_GATE } from "./cases/judge.ts";
import { LIVE_GATE } from "./cases/live.ts";
import { PM_GATE } from "./cases/pm.ts";
import { REFERENCES_GATE } from "./cases/references.ts";
import { REGISTRY_GATE } from "./cases/registry.ts";
import { SCHEMA_GATE } from "./cases/schema.ts";
import { SECURITY_GATE } from "./cases/security.ts";
import { VISIBILITY_GATE } from "./cases/visibility.ts";
import { BENCH_GATE } from "./cases/bench.ts";
import { E2E_GATE } from "./cases/e2e.ts";
import { SECURITY_MATRIX_GATE } from "./cases/security_matrix.ts";
import { SUPPLY_CHAIN_GATE } from "./cases/supply_chain.ts";

/** Every gate the runner knows, in the order it reports them. */
export const GATES: readonly Gate[] = [
  PM_GATE,
  BRIEF_LEAK_GATE,
  ALGO_LEAK_GATE,
  REFERENCES_GATE,
  REGISTRY_GATE,
  DOC_COUNTS_GATE,
  FEATURE_GATES_GATE,
  SCHEMA_GATE,
  DEPLOY_GATE,
  OBJECTS_GATE,
  PIPELINE_GATE,
  SECURITY_GATE,
  ADR_LINKS_GATE,
  SCHEMA_DOC_GATE,
  CI_DISK_GATE,
  CI_PARITY_GATE,
  CLAIM_GATE,
  CONTENT_GATE,
  VISIBILITY_GATE,
  JUDGE_GATE,
  ISOLATION_GATE,
  LIVE_GATE,
  SECURITY_MATRIX_GATE,
  E2E_GATE,
  BENCH_GATE,
  SUPPLY_CHAIN_GATE,
];

const assertUniqueIds = (gates: readonly Gate[]): void => {
  const seen = new Set<string>();
  for (const gate of gates) {
    if (seen.has(gate.id)) throw new Error(`duplicate gate id "${gate.id}" in the registry`);
    seen.add(gate.id);
  }
};

assertUniqueIds(GATES);

/** The gate registered under `id`; throws naming every known id when there is none. */
export function gateById(id: string): Gate {
  const gate = GATES.find((entry) => entry.id === id);
  if (gate === undefined) {
    throw new Error(`unknown gate "${id}"; known gates: ${GATES.map((entry) => entry.id).join(", ")}`);
  }
  return gate;
}
