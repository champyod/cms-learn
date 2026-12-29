import type { Gate } from "../contract.ts";

/// The objects gate: one client, a missing object refused by name, and a deployment that refuses to
/// start without a credential. Every case here breaks one of those and expects the gate to say so.
export const OBJECTS_GATE: Gate = {
  id: "objects",
  needs: ["build/safety/core/cms_object_get", "build/safety/core/cms_object_put", "build/safety/services/api/cms_api"],
  stage: [
    "services/api/tests/object_readers_e2e.sh",
    "services/api/templates",
    "content",
    "core/include/cms/object_store.hpp",
    "core/src/object_store.cpp",
    "core/src/object_get.cpp",
    "core/CMakeLists.txt",
    "deploy",
    "docs/dependencies.md",
    "tools",
    "web/public",
  ],
  // The staged tree is a copy without build products, so the reader comes from the real checkout: the
  // cases are about the gate's assertions, not about compiling the client again.
  command: {
    command: "bash",
    args: ["tools/check-objects.sh"],
    env: {
      CMS_OBJECT_GET: "{repo}/build/safety/core/cms_object_get",
      CMS_OBJECT_PUT: "{repo}/build/safety/core/cms_object_put",
      CMS_API_BINARY: "{repo}/build/safety/services/api/cms_api",
    },
  },
  cases: [
    {
      name: "control",
      expect: { status: "zero" },
    },
    {
      // The CI gate container clones vcpkg into the checkout root, so its buildtrees name the SDK's own
      // types; the other generated package trees do too. None of them is a second client of ours.
      name: "generated-caches-are-not-clients",
      plant: [
        {
          kind: "write",
          path: ".vcpkg-root/buildtrees/aws-sdk-cpp/src/1.11.900-probe/ListObjectsV2PaginationIntegrationTest.cpp",
          content: "#include <aws/s3/S3Client.h>\n// a vcpkg buildtree file, not a client of ours\n",
        },
        {
          kind: "write",
          path: ".cache/aws-sdk-cpp/include/aws/s3/S3Client.hpp",
          content: "#pragma once\nnamespace Aws::S3 {}\n",
        },
        {
          kind: "write",
          path: "node_modules/aws-sdk-probe/src/client.cpp",
          content: "#include <aws/s3/S3Client.h>\n",
        },
      ],
      expect: { status: "zero" },
    },
    {
      // A second client: one more file that names the SDK's types is a second place the refusal rules can
      // drift, and the gate's job is to keep the count at one.
      name: "second-client",
      plant: [
        {
          kind: "write",
          path: "services/api/src/object_store_copy.cpp",
          content: "#include <aws/s3/S3Client.h>\n// a second client, deliberately\n",
        },
      ],
      expect: { status: "non-zero", message: "a second client speaks to the store" },
    },
    {
      // The deployment loses its refusal: with the compose no longer requiring the Garage credential, a
      // stack would start against an allow-all store and nothing would say so.
      name: "credential-not-required",
      plant: [
        {
          kind: "run",
          script:
            "sed -i 's|${GARAGE_ACCESS_KEY_ID:?set GARAGE_ACCESS_KEY_ID in .env}|${GARAGE_ACCESS_KEY_ID:-}|' deploy/docker-compose.yml",
          verify: "grep -q 'GARAGE_ACCESS_KEY_ID:-' deploy/docker-compose.yml",
        },
      ],
      expect: { status: "non-zero", message: "does not require GARAGE_ACCESS_KEY_ID" },
    },
    {
      // The proof lost: with the readers case forced to skip, the gate must refuse rather than report success.
      // This is the case that would have caught the hole a skipped dependency left in the suite.
      name: "readers-proof-skipped",
      plant: [
        {
          kind: "write",
          path: "services/api/tests/object_readers_e2e.sh",
          content: "#!/usr/bin/env bash\necho \"  skipped: forced by the falsifier\"\nexit 77\n",
        },
      ],
      expect: { status: "non-zero", message: "the object readers proof did not run" },
    },
    {
      // A credential in a tracked file: the example is read by every operator and committed forever.
      name: "credential-in-example",
      plant: [
        {
          kind: "patch",
          path: "deploy/.env.example",
          find: "GARAGE_SECRET_ACCESS_KEY=\n",
          replace: "GARAGE_SECRET_ACCESS_KEY=probe-secret-key\n",
        },
      ],
      expect: { status: "non-zero", message: "ships a credential" },
    },
  ],
};
