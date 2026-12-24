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
  "check:content:db|check:content:db|gate:cpp"
  "falsify:content-db|falsify:content-db|gate:cpp"
  "check:unseen|check:unseen|gate:cpp"
  "falsify:unseen|falsify:unseen|gate:cpp"
  "check:objects|check:objects|gate:cpp"
  "check:objects:falsify|check:objects:falsify|gate:cpp"
  "check:verify|check:verify|gate:cpp"
  "check:templates|check:templates|"
  "falsify:templates|falsify:templates|"
  "check:island|check:island|"
  "falsify:island|falsify:island|"
  "check:settings|check:settings|"
  "falsify:settings|falsify:settings|"
  "check:catalogue|check:catalogue|"
  "check:generator|check:generator|gate:cpp"
  "falsify:generator|falsify:generator|gate:cpp"
  "check:brief-leak|check:brief-leak|"
  "check:brief-leak:falsify|check:brief-leak:falsify|"
  "check:algo-leak|check:algo-leak|"
  "check:algo-leak:falsify|check:algo-leak:falsify|"
  "check:publish|check:publish|gate:cpp"
  "falsify:publish|falsify:publish|gate:cpp"
  "check:pipeline|check:pipeline|gate:cpp"
  "check:pipeline:falsify|check:pipeline:falsify|gate:cpp"
  "check:isolation|check:isolation|"
  "check:isolation:falsify|check:isolation:falsify|"
  "check:security|check:security|"
  "check:security:falsify|check:security:falsify|"
  "check:render|check:render|gate:cpp"
  "falsify:render|falsify:render|gate:cpp"
  "check:scaffold|check:scaffold|"
  "check:visibility|check:visibility|gate:cpp"
  "check:visibility:falsify|check:visibility:falsify|gate:cpp"
  "check:judge|check:judge|gate:cpp"
  "check:judge:falsify|check:judge:falsify|gate:cpp"
  "check:claim|check:claim|"
  "falsify:claim|falsify:claim|"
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
# bun run check:db:falsify, bun run check:content:db, bun run falsify:content-db, bun run check:unseen,
# bun run falsify:unseen, bun run check:objects, bun run check:objects:falsify, bun run check:verify,
# bun run check:templates, bun run falsify:templates, bun run check:island, bun run falsify:island,
# bun run check:settings, bun run falsify:settings, bun run check:catalogue, bun run check:generator,
# bun run falsify:generator, bun run check:brief-leak, bun run check:brief-leak:falsify, bun run check:algo-leak,
# bun run check:algo-leak:falsify, bun run check:publish, bun run falsify:publish, bun run check:pipeline,
# bun run check:pipeline:falsify, bun run check:isolation, bun run check:isolation:falsify, bun run check:security,
# bun run check:security:falsify, bun run check:render, bun run falsify:render, bun run check:scaffold,
# bun run check:visibility, bun run check:visibility:falsify, bun run check:judge, bun run check:judge:falsify,
# bun run check:claim, bun run falsify:claim, bun run check:live, bun run check:live:falsify,
# bun run check:security-matrix, bun run check:security-matrix:falsify, bun run check:e2e,
# bun run check:e2e:falsify, bun run check:bench, bun run check:bench:falsify, bun run check:supply-chain,
# bun run check:supply-chain:falsify, bun run check:supply-chain:scan

bash "$repo/tools/gate-stages.sh" gate:all "${STAGES[@]}"
