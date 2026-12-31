import type { FalsifyCase, Gate } from "../contract.ts";

const red = (message: string): FalsifyCase["expect"] => ({ status: "non-zero", message, messageMatch: "case-insensitive" });

/// The supply-chain gate: digest-pinned compose images, pins.json evidence for every ADR 0085 artifact,
/// byte-identical CycloneDX/SPDX SBOMs, and the Trivy configuration and wrapper contract.
export const SUPPLY_CHAIN_GATE: Gate = {
  id: "supply-chain",
  stage: [
    "cli",
    "deploy",
    "docs/dependencies.md",
    "tools",
  ],
  command: { command: "bash", args: ["tools/bench/supply-chain/check-supply-chain.sh"] },
  cases: [
    {
      name: "control",
      expect: { status: "zero" },
    },
    {
      name: "non-product-cache-dockerfiles-ignored",
      plant: [
        {
          kind: "write",
          path: ".vcpkg-root/ports/windows/Dockerfile",
          content: "FROM mcr.microsoft.com/windows/servercore:ltsc2022\n",
        },
        {
          kind: "write",
          path: ".cache/tools/Dockerfile",
          content: "FROM mcr.microsoft.com/windows/nanoserver:ltsc2022\n",
        },
      ],
      expect: { status: "zero" },
    },
    {
      name: "compose-image-unpinned",
      plant: [
        {
          kind: "replaceAll",
          path: "deploy/docker-compose.yml",
          find: "crowdsecurity/crowdsec:v1.8.2@sha256:65b74942f7e7ed5c60fde4ac15fc4ba715904c398c8b16dd451f4907d90347d4",
          replace: "crowdsecurity/crowdsec:v1.8.2",
          matches: 2,
        },
      ],
      expect: red("deploy/docker-compose.yml image crowdsecurity/crowdsec:v1.8.2 is not pinned by digest"),
    },
    {
      name: "pinned-artifact-removed",
      plant: [
        {
          kind: "json",
          path: "tools/bench/supply-chain/pins.json",
          edits: [{ kind: "set", pointer: ["artifacts", { match: "name", equals: "dbmate" }, "name"], value: "dbmate-removed" }],
        },
      ],
      expect: red('pins.json has no artifact "dbmate"'),
    },
    {
      name: "walg-digest-changed-without-evidence",
      plant: [
        {
          kind: "patch",
          path: "tools/bench/supply-chain/pins.json",
          find: "sha256:5dac31ca337fda10a0e22cf722ee751cd64d4b972fb99fe3cedac1f73f5a2fa4",
          replace: "sha256:5dac31ca337fda10a0e22cf722ee751cd64d4b972fb99fe3cedac1f73f5a2fa5",
        },
      ],
      expect: red("wal-g pin payload does not appear in its evidence"),
    },
    {
      name: "https-pin-evidence-emptied",
      plant: [
        {
          kind: "json",
          path: "tools/bench/supply-chain/pins.json",
          edits: [{ kind: "set", pointer: ["artifacts", { match: "name", equals: "k6" }, "evidence"], value: "" }],
        },
      ],
      expect: red("pins.json artifact k6 carries no evidence string for its pin"),
    },
    {
      name: "https-evidence-loses-checked-date",
      plant: [
        {
          kind: "json",
          path: "tools/bench/supply-chain/pins.json",
          edits: [
            {
              kind: "set",
              pointer: ["artifacts", { match: "name", equals: "dbmate" }, "evidence"],
              value: "https://github.com/amacneil/dbmate/releases/download/v2.39.0/dbmate-linux-amd64 sha256:a11ed8783821c7b43bb00b5e9a25ff01114826576077c496907830d691ed7b5c",
            },
          ],
        },
      ],
      expect: red("pins.json artifact dbmate https evidence needs a checked YYYY-MM-DD date"),
    },
    {
      name: "compose-image-license-missing",
      plant: [
        {
          kind: "json",
          path: "tools/bench/supply-chain/pins.json",
          edits: [{ kind: "set", pointer: ["image_licenses", "signoz/signoz"], value: "" }],
        },
      ],
      expect: red("pins.json image_licenses has no licence for compose image signoz/signoz"),
    },
    {
      name: "dockerfile-base-image-unlicensed",
      plant: [{ kind: "patch", path: "deploy/services/Dockerfile", find: "FROM debian:trixie-slim@sha256:f6b08b09a05725f9431502d3b5714f5c4576e82c1a84fa1debe0c24a7e0c3ec4 AS runtime-slim", replace: "FROM alpine:3.21 AS runtime-slim" }],
      expect: red("no licence for image alpine"),
    },
    {
      name: "rust-builder-image-unlicensed",
      plant: [{ kind: "json", path: "tools/bench/supply-chain/pins.json", edits: [{ kind: "set", pointer: ["image_licenses", "rust"], value: "" }] }],
      expect: red("no licence for image rust"),
    },
    {
      name: "source-evidence-lost",
      plant: [
        {
          kind: "patch",
          path: "deploy/backup/Dockerfile",
          find: "ARG WALG_SHA256=5dac31ca337fda10a0e22cf722ee751cd64d4b972fb99fe3cedac1f73f5a2fa4",
          replace: "ARG WALG_SHA256=0000000000000000000000000000000000000000000000000000000000000000",
        },
      ],
      expect: red("evidence"),
    },
    {
      name: "dockerfile-sha512-drift",
      plant: [
        {
          kind: "patch",
          path: "deploy/services/Dockerfile",
          find: "12944d5acf2d4e9b1106319080f31515aa46ba6eed4339d960bc79b10576cf4ff5d86e70687632f1efe4ccf1f4f6b6049ca181df8532428f66f2a1071f3412d5",
          replace: "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000",
        },
      ],
      expect: red("pins.json artifact trantor evidence"),
    },
    {
      name: "ci-source-installer-sha512-drift",
      plant: [
        {
          kind: "patch",
          path: "tools/bench/supply-chain/install-source-deps.sh",
          find: "TRANTOR_SHA512=12944d5acf2d4e9b1106319080f31515aa46ba6eed4339d960bc79b10576cf4ff5d86e70687632f1efe4ccf1f4f6b6049ca181df8532428f66f2a1071f3412d5",
          replace: "TRANTOR_SHA512=11111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111",
        },
      ],
      expect: red("sha512 payload does not appear in the CI source-dependency installer"),
    },
    {
      name: "cyclonedx-sbom-drifts",
      plant: [
        {
          kind: "json",
          path: "tools/bench/supply-chain/sbom/cms-learn.cdx.json",
          edits: [{ kind: "set", pointer: ["components", { match: "name", equals: "crowdsecurity/crowdsec" }, "version"], value: "v9.9.9" }],
        },
      ],
      expect: red("cms-learn.cdx.json (CycloneDX SBOM) is stale against pins.json"),
    },
    {
      name: "spdx-sbom-missing",
      plant: [{ kind: "remove", path: "tools/bench/supply-chain/sbom/cms-learn.spdx.json" }],
      expect: red("cms-learn.spdx.json (SPDX SBOM) is missing"),
    },
    {
      name: "trivy-secret-scanner-removed",
      plant: [{ kind: "patch", path: "tools/bench/supply-chain/trivy.yaml", find: "    - vuln\n    - secret\n    - misconfig\n", replace: "    - vuln\n    - misconfig\n" }],
      expect: red("trivy.yaml does not enable the secret scanner"),
    },
    {
      name: "trivy-exit-code-zero",
      plant: [{ kind: "patch", path: "tools/bench/supply-chain/trivy.yaml", find: "exit-code: 1", replace: "exit-code: 0" }],
      expect: red("trivy.yaml must set exit-code: 1"),
    },
    {
      name: "trivy-scans-unfixed-vulnerabilities",
      plant: [{ kind: "patch", path: "tools/bench/supply-chain/trivy.yaml", find: "ignore-unfixed: true", replace: "ignore-unfixed: false" }],
      expect: red("trivy.yaml must set vulnerability.ignore-unfixed: true"),
    },
    {
      name: "trivy-severity-lowered",
      plant: [{ kind: "patch", path: "tools/bench/supply-chain/trivy.yaml", find: "    - HIGH\n    - CRITICAL\n", replace: "    - LOW\n    - CRITICAL\n" }],
      expect: red("trivy.yaml does not scan at HIGH severity"),
    },
  ],
};
