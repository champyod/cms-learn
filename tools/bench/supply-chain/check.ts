import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";

import { COMPOSE_FILES, readPins, renderSbom, type PinArtifact } from "./generate-sbom.ts";

const REQUIRED_ARTIFACTS = [
  "gcc", "clang-tidy", "rust", "bun", "nsjail", "kafel", "pgschema", "trivy",
  "tree-sitter", "tree-sitter-c", "trantor", "drogon", "simdjson", "sqlpp23", "aws-sdk-cpp",
  "catch2", "inja", "nats.c", "grpc", "protobuf", "cmake",
  "curl", "jsoncpp", "spdlog", "brotli", "c-ares", "libuuid", "zlib", "libsodium",
  "libpq", "wal-g", "restic", "dbmate", "squawk", "k6",
];
const DIGEST_PIN = /^sha256:[0-9a-f]{64}$/;
const SHA512_PIN = /^sha512:[0-9a-f]{128}$/;
const VERSION_PIN = /^version:[A-Za-z0-9._:+~-]+$/;
const IMAGE_LINE = /^\s+image:\s+(\S+)\s*$/gm;

const PIN_STATUSES = new Set(["pinned-in-tree", "pinned-release", "approved-release-not-in-tree"]);

function httpsEvidenceErrors(label: string, artifact: PinArtifact): string[] {
  const errors: string[] = [];
  if (!/checked 20[0-9]{2}-[0-9]{2}-[0-9]{2}/.test(artifact.evidence)) errors.push(`${label} https evidence needs a checked YYYY-MM-DD date`);
  if (!artifact.evidence.includes(artifact.source)) errors.push(`${label} https evidence does not name its source URL`);
  return errors;
}

function artifactErrors(root: string, artifact: PinArtifact): string[] {
  const errors: string[] = [];
  const label = `pins.json artifact ${artifact.name}`;
  for (const field of ["kind", "version", "license", "pin", "source", "evidence", "used_for", "status"] as const) {
    if (typeof artifact[field] !== "string" || artifact[field].trim() === "") errors.push(`${label} has no ${field}`);
  }
  if (!PIN_STATUSES.has(artifact.status)) errors.push(`${label} status "${artifact.status}" is not one of pinned-in-tree, pinned-release, approved-release-not-in-tree`);
  if (!DIGEST_PIN.test(artifact.pin) && !SHA512_PIN.test(artifact.pin) && !VERSION_PIN.test(artifact.pin)) errors.push(`${label} pin "${artifact.pin}" is neither sha256:<64 hex>, sha512:<128 hex> nor version:<...>`);
  if (artifact.pin_kind === "digest" && !DIGEST_PIN.test(artifact.pin)) errors.push(`${label} is declared a digest pin but its pin is not sha256:<64 hex>`);
  if (artifact.pin_kind === "sha512" && !SHA512_PIN.test(artifact.pin)) errors.push(`${label} is declared a sha512 pin but its pin is not sha512:<128 hex>`);
  if (artifact.pin_kind === "version" && !VERSION_PIN.test(artifact.pin)) errors.push(`${label} is declared a version pin but its pin is not version:<...>`);
  const payload = artifact.pin.slice(artifact.pin.indexOf(":") + 1);
  if (artifact.evidence.trim() === "") errors.push(`${label} carries no evidence string for its pin`);
  else if (!artifact.evidence.includes(payload)) errors.push(`${label} pin payload does not appear in its evidence`);
  if (artifact.pin_kind === "sha512") {
    for (const [file, description] of [
      ["deploy/services/Dockerfile", "service Dockerfile"],
      ["tools/bench/supply-chain/install-source-deps.sh", "CI source-dependency installer"],
    ] as const) {
      const path = join(root, file);
      if (!existsSync(path) || !readFileSync(path, "utf8").includes(payload)) {
        errors.push(`${label} sha512 payload does not appear in the ${description} (${file})`);
      }
    }
  }
  if (artifact.status === "pinned-in-tree") {
    if (artifact.source.startsWith("https://")) {
      errors.push(`${label} is pinned-in-tree but its source is a URL`);
      return errors;
    }
    const sourcePath = join(root, artifact.source);
    if (!existsSync(sourcePath)) {
      errors.push(`${label} source ${artifact.source} does not exist in the tree`);
      return errors;
    }
    if (artifact.evidence !== "" && !readFileSync(sourcePath, "utf8").includes(artifact.evidence)) errors.push(`${label} evidence "${artifact.evidence}" is not in ${artifact.source}`);
    return errors;
  }
  if (!artifact.source.startsWith("https://")) {
    errors.push(`${label} status ${artifact.status} needs an https release source, not ${artifact.source}`);
    return errors;
  }
  errors.push(...httpsEvidenceErrors(label, artifact));
  if (artifact.status === "approved-release-not-in-tree") {
    const docsPath = join(root, "docs/dependencies.md");
    const docs = existsSync(docsPath) ? readFileSync(docsPath, "utf8") : "";
    if (!new RegExp(`\\|\\s*${artifact.name}\\s*\\|\\s*not yet pinned`, "i").test(docs)) {
      errors.push(`${label} is approved-release-not-in-tree, but docs/dependencies.md does not say "${artifact.name} | not yet pinned" — the two claims contradict`);
    }
  }
  return errors;
}

function pinsErrors(root: string): { errors: string[]; pins: ReturnType<typeof readPins> | null } {
  const errors: string[] = [];
  let pins: ReturnType<typeof readPins>;
  try {
    pins = readPins(root);
  } catch (error) {
    return { errors: [`tools/bench/supply-chain/pins.json cannot be read: ${error instanceof Error ? error.message : String(error)}`], pins: null };
  }
  const names = pins.artifacts.map((artifact) => artifact.name);
  for (const required of REQUIRED_ARTIFACTS) if (!names.includes(required)) errors.push(`pins.json has no artifact "${required}" (ADR 0085 requires its pin)`);
  const seen = new Set<string>();
  for (const name of names) {
    if (seen.has(name)) errors.push(`pins.json lists artifact "${name}" twice`);
    seen.add(name);
  }
  for (const artifact of pins.artifacts) errors.push(...artifactErrors(root, artifact));
  return { errors, pins };
}

function imageErrors(root: string, pins: ReturnType<typeof readPins> | null): string[] {
  const errors: string[] = [];
  let count = 0;
  const licenses = pins?.image_licenses ?? {};
  for (const [repository, note] of Object.entries(pins?.image_license_notes ?? {})) {
    if ((licenses[repository] ?? "").trim() === "") errors.push(`pins.json image_license_notes names ${repository}, which has no licence in image_licenses`);
    if (note.trim() === "") errors.push(`pins.json image_license_notes for ${repository} is empty`);
  }
  for (const file of COMPOSE_FILES) {
    const path = join(root, file);
    if (!existsSync(path)) {
      errors.push(`${file} is missing; the SBOM reads its digest-pinned images`);
      continue;
    }
    const text = readFileSync(path, "utf8");
    for (const match of text.matchAll(IMAGE_LINE)) {
      count += 1;
      const ref = match[1] ?? "";
      if (!/@sha256:[0-9a-f]{64}$/.test(ref)) errors.push(`${file} image ${ref} is not pinned by digest`);
      const repository = ref.split("@")[0]?.split(":")[0] ?? ref;
      if ((licenses[repository] ?? "").trim() === "") errors.push(`pins.json image_licenses has no licence for compose image ${repository}`);
    }
  }
  if (count === 0) errors.push("deploy/docker-compose.yml declares no image; the SBOM would be empty");
  return errors;
}

function sbomErrors(root: string): string[] {
  let rendered: ReturnType<typeof renderSbom>;
  try {
    rendered = renderSbom(root);
  } catch (error) {
    return [`the SBOM cannot be rendered: ${error instanceof Error ? error.message : String(error)}`];
  }
  const errors: string[] = [];
  const files: readonly [string, string, string][] = [
    ["tools/bench/supply-chain/sbom/cms-learn.cdx.json", rendered.cyclonedx, "CycloneDX"],
    ["tools/bench/supply-chain/sbom/cms-learn.spdx.json", rendered.spdx, "SPDX"],
  ];
  for (const [file, expected, label] of files) {
    const path = join(root, file);
    if (!existsSync(path)) {
      errors.push(`${file} (${label} SBOM) is missing; regenerate with bun run tools/bench/supply-chain/generate-sbom.ts --write`);
      continue;
    }
    if (readFileSync(path, "utf8") !== expected) errors.push(`${file} (${label} SBOM) is stale against pins.json and the compose images; regenerate with --write`);
  }
  return errors;
}

function trivyErrors(root: string, pins: ReturnType<typeof readPins> | null): string[] {
  const errors: string[] = [];
  const configPath = join(root, "tools/bench/supply-chain/trivy.yaml");
  if (!existsSync(configPath)) return ["tools/bench/supply-chain/trivy.yaml is missing"];
  let config: Record<string, unknown>;
  try {
    config = Bun.YAML.parse(readFileSync(configPath, "utf8")) as Record<string, unknown>;
  } catch (error) {
    return [`trivy.yaml is not valid YAML: ${error instanceof Error ? error.message : String(error)}`];
  }
  const scan = (config.scan ?? {}) as Record<string, unknown>;
  const scanners = Array.isArray(scan.scanners) ? scan.scanners.map(String) : [];
  for (const scanner of ["vuln", "secret", "misconfig"]) if (!scanners.includes(scanner)) errors.push(`trivy.yaml does not enable the ${scanner} scanner`);
  const severity = Array.isArray(scan.severity) ? scan.severity.map(String) : [];
  for (const level of ["HIGH", "CRITICAL"]) if (!severity.includes(level)) errors.push(`trivy.yaml does not scan at ${level} severity`);
  if (config["exit-code"] !== 1) errors.push("trivy.yaml must set exit-code: 1 so a finding fails the scan");
  const vulnerability = (config.vulnerability ?? {}) as Record<string, unknown>;
  if (vulnerability["ignore-unfixed"] !== true) errors.push("trivy.yaml must set vulnerability.ignore-unfixed: true (an unfixable finding is not actionable)");
  const skipDirs = Array.isArray(scan["skip-dirs"]) ? scan["skip-dirs"].map(String) : [];
  if (!skipDirs.includes(".git")) errors.push("trivy.yaml must skip .git");
  const wrapperPath = join(root, "tools/bench/supply-chain/trivy-scan.sh");
  if (!existsSync(wrapperPath)) errors.push("tools/bench/supply-chain/trivy-scan.sh is missing");
  else {
    const wrapper = readFileSync(wrapperPath, "utf8");
    const trivyPin = pins?.artifacts.find((artifact) => artifact.name === "trivy")?.pin ?? "";
    for (const needle of ["--config", "trivy.yaml", "aquasec/trivy:0.66.0", trivyPin, "--scanners vuln,secret", "config --config", "--severity MEDIUM,HIGH,CRITICAL", "docker pull", "exit 77", "failed to download"]) {
      if (needle === "" || !wrapper.includes(needle)) errors.push(`trivy-scan.sh lost ${needle === "" ? "the pinned Trivy digest" : needle}`);
    }
  }
  return errors;
}

function main(argv: readonly string[]): number {
  const index = argv.indexOf("--root");
  const root = index >= 0 && argv[index + 1] !== undefined ? argv[index + 1] : process.cwd();
  const pins = pinsErrors(root);
  const errors = [...pins.errors, ...imageErrors(root, pins.pins), ...sbomErrors(root), ...trivyErrors(root, pins.pins)];
  if (errors.length > 0) {
    console.error("supply-chain FAILED");
    for (const error of errors) console.error(`  - ${error}`);
    return 1;
  }
  console.log(
    `  ${pins.pins?.artifacts.length ?? 0} pinned artifacts, every compose image digest-pinned, CycloneDX 1.6 + SPDX 2.3 SBOMs match, ` +
      "Trivy scans vuln+secret+misconfig at HIGH/CRITICAL with exit-code 1",
  );
  return 0;
}

if (import.meta.main) process.exitCode = main(process.argv.slice(2));
