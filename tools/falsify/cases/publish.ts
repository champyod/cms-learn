import type { Gate } from "../contract.ts";

const GENERATOR = "{repo}/build/safety/services/judge/cms_generate_task";
const PROMOTER = "{repo}/build/safety/services/judge/cms_promote_task";
const REFERENCE = "{repo}/build/safety/references/ref_range_sum_query_main";

/// The publish gate, ported from the shell falsifier so the runner refuses once when its build is absent. The two
/// planted promoters carry the falsification the shell harness asserted: one publishes anything, one never can.
export const PUBLISH_GATE: Gate = {
  id: "publish",
  needs: [
    "build/safety/services/judge/cms_generate_task",
    "build/safety/services/judge/cms_promote_task",
    "build/safety/references/ref_range_sum_query_main",
  ],
  stage: ["content", "deploy", "docs/dependencies.md", "tools"],
  command: { command: "bash", args: ["tools/check-publish.sh", GENERATOR, PROMOTER, REFERENCE] },
  cases: [
    {
      name: "the committed generator and promoter",
      expect: { status: "zero" },
    },
    {
      name: "a promoter that publishes without evidence is refused",
      plant: [
        {
          kind: "write",
          path: "promoter-always.sh",
          content: "#!/usr/bin/env bash\nmkdir -p \"$2\"\nprintf 'published\\n' >\"$2/fake.json\"\nexit 0\n",
        },
      ],
      command: {
        command: "bash",
        args: [
          "-c",
          'chmod +x "$1" && bash tools/check-publish.sh "$2" "$1" "$3"',
          "publish-always",
          "{root}/promoter-always.sh",
          GENERATOR,
          REFERENCE,
        ],
      },
      expect: { status: "non-zero", message: "the promoter published it anyway" },
    },
    {
      name: "a promoter that can never publish is refused",
      plant: [
        {
          kind: "write",
          path: "promoter-never.sh",
          content: "#!/usr/bin/env bash\nexit 1\n",
        },
      ],
      command: {
        command: "bash",
        args: [
          "-c",
          'chmod +x "$1" && bash tools/check-publish.sh "$2" "$1" "$3"',
          "publish-never",
          "{root}/promoter-never.sh",
          GENERATOR,
          REFERENCE,
        ],
      },
      expect: { status: "non-zero", message: "refused a verified certificate" },
    },
  ],
};
