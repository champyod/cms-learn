#!/usr/bin/env bash
# The fast tier: what a change must pass, and nothing that belongs to the nightly proof.
#
# The project has two tiers. A change runs this one: the schema, the content, the build, the unit,
# live and end-to-end cases, and the fast gates over what they produced. The full proof — every
# falsification, the clang-tidy analysis, the deploy contract, the security scan, sandbox isolation,
# the control client — is `bun run gate:all`, which still contains all of it and runs nightly. This
# script never deletes a gate; it runs the fast subset and says on its last line what it left for the
# full tier.
#
# Every step here has to pass wherever this tier runs, which includes a gcc container with no package
# manager of its own and no docker socket. A gate whose prerequisite is one of those is not a fast-tier
# gate: `check:security` needs the daemon and runs in CI's security job, `check:cli` audits the C++26
# `cmsctl` target in its gate matrix — the reach gate would fail if either were in no tier at all.
#
# The reporting is not this file's: tools/gate-stages.sh owns it for both tiers. Here each step is
# "key|label|prerequisites|command", so a step that needs the C++ build is not attempted (and not
# failed) when the build step could not configure.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo" || exit 1

export STAGES_FOOTER=$'gate:fast did not run: every falsification, clang-tidy static analysis, the deploy contract, the security scan, sandbox isolation, the control client — the full proof is `bun run gate:all`.'

# The steps, in the order the fast tier runs them, with the C++ build as the only prerequisite any of them
# declare: everything that reads build/safety waits for it, the tree readers do not.
STEPS=(
  "schema|schema||bun run check:schema"
  "content|content||bun run validate"
  "vocabulary|vocabulary||bash -c 'bun run vocab:build && bun run vocab:gate && bun run vocab:gate:falsify'"
  "references|references||bun run check:references"
  "registry|feature registry||bun run check:registry"
  "reach|gate reachability||bash -c 'bun run check:gate-reach && bun run check:gate-reach:falsify'"
  "cpp|cpp build, unit, live and end-to-end cases||bun run check:cpp:fast"
  "db|database||bun run check:db"
  "contentdb|content database|cpp|bun run check:content:db"
  "unseen|query plan|cpp|bun run check:unseen"
  "visibility|visibility|cpp|bun run check:visibility"
  "verify|verifier|cpp|bun run check:verify"
  "judge|judge|cpp|bun run check:judge"
  "render|render|cpp|bun run check:render"
  "live|live database cases|cpp|bun run check:live"
  "templates|templates||bun run check:templates"
  "island|editor island||bun run check:island"
  "settings|settings||bun run check:settings"
  "catalogue|catalogue||bun run check:catalogue"
  "generator|generator|cpp|bun run check:generator"
  "brief|brief leak||bun run check:brief-leak"
  "algo|algorithm leak||bun run check:algo-leak"
  "publish|publish|cpp|bun run check:publish"
  "pipeline|generation barrier|cpp|bun run check:pipeline"
  "scaffold|workspace scaffold||bun run check:scaffold"
  "pm|package manager||bun run check:pm"
  "check:supply-chain|supply chain static||bun run check:supply-chain"
  "check:e2e|e2e contract||bun run check:e2e"
  "check:security-matrix|security matrix static||bun run check:security-matrix"
  "check:bench|bench static||bun run check:bench"
)

bash "$repo/tools/gate-stages.sh" gate:fast "${STEPS[@]}"
