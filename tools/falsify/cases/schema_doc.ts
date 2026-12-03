import type { Gate } from "../contract.ts";

/// The schema-document gate: every table the schema creates must be named in docs/schema.md, and a planted
/// table the document never mentions is refused by name.
export const SCHEMA_DOC_GATE: Gate = {
  id: "schema-doc",
  stage: ["deploy/schema", "docs/schema.md"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-schema-doc.ts", "--root", "{root}"],
  },
  cases: [
    {
      name: "the shipped schema and document",
      expect: { status: "zero" },
    },
    {
      name: "a table the document never names",
      plant: [
        {
          kind: "patch",
          path: "deploy/schema/content.sql",
          find: "CREATE TABLE content_seed (\n",
          replace: "CREATE TABLE undocumented_fixture (\n  id integer\n);\n\nCREATE TABLE content_seed (\n",
        },
      ],
      expect: { status: "non-zero", message: "undocumented_fixture" },
    },
  ],
};
