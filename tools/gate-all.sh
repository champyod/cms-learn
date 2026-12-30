#!/usr/bin/env bash
# The full tier: every stage, with the stages it needs, through the one shared stage runner.
#
# tools/gate-stages.sh owns the reporting for both tiers; this file owns only the full tier's stage list and
# the prerequisites between its stages. A stage that needs nothing from a failed stage still runs and reports
# its own state; the exit is zero only when every stage passed.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo" || exit 1

# name|prerequisites. Anything that reads build/safety needs gate:cpp, the stage that configures and builds it.
STAGES=(
  "gate|gate|"
  "gate:deploy|gate:deploy|"
  "gate:cpp|gate:cpp|"
  "check:pm|check:pm|"
  "check:pm:falsify|check:pm:falsify|"
  "falsify:runner-selfcheck|falsify:runner-selfcheck|"
  "check:cli|check:cli|"
  "check:cli:falsify|check:cli:falsify|"
  "check:db|check:db|"
  "check:db:falsify|check:db:falsify|"
  "check:island|check:island|gate:cpp"
  "falsify:island|falsify:island|gate:cpp"
  "check:catalogue|check:catalogue|"
  "check:brief-leak|check:brief-leak|"
  "check:brief-leak:falsify|check:brief-leak:falsify|"
  "check:algo-leak|check:algo-leak|"
  "check:algo-leak:falsify|check:algo-leak:falsify|"
  "check:pipeline|check:pipeline|gate:cpp"
  "check:pipeline:falsify|check:pipeline:falsify|gate:cpp"
  "check:security|check:security|"
  "check:security:falsify|check:security:falsify|"
  "check:scaffold|check:scaffold|"
  "check:live|check:live|gate:cpp"
  "check:live:falsify|check:live:falsify|gate:cpp"
  "check:security-matrix|check:security-matrix|"
  "check:security-matrix:falsify|check:security-matrix:falsify|"
  "check:e2e|check:e2e|"
  "check:e2e:falsify|check:e2e:falsify|"
  "check:bench|check:bench|"
  "check:bench:falsify|check:bench:falsify|"
  "check:supply-chain|check:supply-chain|"
  "check:supply-chain:falsify|check:supply-chain:falsify|"
  "check:supply-chain:scan|check:supply-chain:scan|"
)

# The stages as tools/check-gate-reach.ts reads them: each name below is one the runner executes above.
# bun run gate, bun run gate:deploy, bun run gate:cpp, bun run check:pm, bun run check:pm:falsify,
# bun run falsify:runner-selfcheck, bun run check:cli, bun run check:cli:falsify, bun run check:db,
# bun run check:db:falsify, bun run check:island, bun run falsify:island, bun run check:catalogue,
# bun run check:brief-leak, bun run check:brief-leak:falsify, bun run check:algo-leak,
# bun run check:algo-leak:falsify, bun run check:pipeline, bun run check:pipeline:falsify,
# bun run check:security, bun run check:security:falsify, bun run check:scaffold,
# bun run check:island, bun run falsify:island, bun run check:pipeline, bun run check:pipeline:falsify,
# bun run check:live, bun run check:live:falsify,
# bun run check:security-matrix, bun run check:security-matrix:falsify, bun run check:e2e,
# bun run check:e2e:falsify, bun run check:bench, bun run check:bench:falsify, bun run check:supply-chain,
# bun run check:supply-chain:falsify, bun run check:supply-chain:scan

bash "$repo/tools/gate-stages.sh" gate:all "${STAGES[@]}"
