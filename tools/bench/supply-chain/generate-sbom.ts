import { existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { join, relative, sep } from "node:path";

const SBOM_DIR = "tools/bench/supply-chain/sbom";
const CYCLONEDX = "cms-learn.cdx.json";
const SPDX = "cms-learn.spdx.json";
/// Every compose file whose digest-pinned images ship in the stack: the base topology and the obs-apm overlay.
export const COMPOSE_FILES = ["deploy/docker-compose.yml", "deploy/docker-compose.apm.yml"] as const;
const IMAGE_LINE = /^\s+image:\s+(\S+)\s*$/gm;
const FROM_LINE = /^\s*FROM\s+(\S+)(?:\s+AS\s+(\S+))?\s*$/gim;
const IMAGE_REF = /^([^@]+?)(?::([^:@]+))?(@sha256:[0-9a-f]{64})?$/;
// Caches that can sit inside the tree (the gate container's vcpkg checkout, tool caches) are not product images.
const SKIPPED_DIRS = new Set([".git", "node_modules", "build", ".vcpkg-root", ".cache"]);

export interface PinArtifact {
  name: string;
  kind: string;
  version: string;
  license: string;
  pin: string;
  pin_kind: string;
  source: string;
  evidence: string;
  used_for: string;
}

export interface Pins {
  schema_version: number;
  description: string;
  image_licenses: Record<string, string>;
  image_license_notes?: Record<string, string>;
  artifacts: readonly PinArtifact[];
}

interface Component {
  name: string;
  version: string;
  type: "container" | "application" | "library";
  purl: string;
  license: string;
  licenseNote: string | null;
  sha256: string | null;
  sha512: string | null;
  source: string;
  description: string;
}

export function readPins(root: string): Pins {
  return JSON.parse(readFileSync(join(root, "tools/bench/supply-chain/pins.json"), "utf8")) as Pins;
}

function rootVersion(root: string): string {
  const path = join(root, "release.toml");
  if (!existsSync(path)) return "0.0.0";
  const match = /^version\s*=\s*"([^"]+)"/m.exec(readFileSync(path, "utf8"));
  return match?.[1] ?? "0.0.0";
}

function imageComponent(ref: string, source: string, description: string, pins: Pins): Component {
  const parsed = IMAGE_REF.exec(ref);
  if (parsed === null) throw new Error(`${source} image ${ref} is not <name>[:<tag>][@sha256:<64 hex>]`);
  const repository = parsed[1] ?? "";
  const tag = parsed[2] ?? "";
  const digest = (parsed[3] ?? "").replace(/^@sha256:/, "");
  const version = tag === "" ? digest : tag;
  const license = pins.image_licenses[repository];
  if (license === undefined || license.trim() === "") throw new Error(`pins.json image_licenses has no licence for image ${repository}`);
  return {
    name: repository,
    version,
    type: "container",
    purl: `pkg:docker/${repository}@${version}`,
    license,
    licenseNote: pins.image_license_notes?.[repository] ?? null,
    sha256: digest === "" ? null : digest,
    sha512: null,
    source,
    description,
  };
}

function composeComponents(root: string, pins: Pins): Component[] {
  const components: Component[] = [];
  for (const file of COMPOSE_FILES) {
    const compose = join(root, file);
    if (!existsSync(compose)) throw new Error(`${file} is missing; the SBOM reads its digest-pinned images`);
    const text = readFileSync(compose, "utf8");
    for (const match of text.matchAll(IMAGE_LINE)) {
      const ref = match[1] ?? "";
      if (!/@sha256:[0-9a-f]{64}$/.test(ref)) throw new Error(`${file} image ${ref} is not pinned as <name>:<tag>@sha256:<64 hex>`);
      components.push(imageComponent(ref, file, "digest-pinned deployment image", pins));
    }
  }
  return components;
}

function dockerfiles(root: string): string[] {
  const found: string[] = [];
  const visit = (dir: string): void => {
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
      if (entry.isDirectory()) {
        if (!SKIPPED_DIRS.has(entry.name)) visit(join(dir, entry.name));
      } else if (entry.name === "Dockerfile" || entry.name.endsWith(".Dockerfile")) {
        found.push(relative(root, join(dir, entry.name)).split(sep).join("/"));
      }
    }
  };
  visit(root);
  return found.sort();
}

function dockerfileComponents(root: string, pins: Pins): Component[] {
  const components: Component[] = [];
  for (const file of dockerfiles(root)) {
    const text = readFileSync(join(root, file), "utf8");
    // A multi-stage FROM may name an earlier stage in the same file; only external images are components.
    const stages = new Set<string>();
    for (const match of text.matchAll(FROM_LINE)) {
      const ref = match[1] ?? "";
      const alias = match[2];
      const key = ref.toLowerCase();
      if (key !== "scratch" && !stages.has(key)) {
        components.push(imageComponent(ref, file, "Dockerfile base image", pins));
      }
      if (alias !== undefined) stages.add(alias.toLowerCase());
    }
  }
  return components;
}

function artifactComponents(pins: Pins): Component[] {
  return pins.artifacts.map((artifact) => ({
    name: artifact.name,
    version: artifact.version,
    type: artifact.kind === "grammar" ? "library" : "application",
    purl: `pkg:generic/${artifact.name}@${artifact.version}`,
    license: artifact.license,
    licenseNote: null,
    sha256: artifact.pin.startsWith("sha256:") ? artifact.pin.slice("sha256:".length) : null,
    sha512: artifact.pin.startsWith("sha512:") ? artifact.pin.slice("sha512:".length) : null,
    source: artifact.source,
    description: artifact.used_for,
  }));
}

export function collectComponents(root: string): Component[] {
  const pins = readPins(root);
  const components = [...composeComponents(root, pins), ...dockerfileComponents(root, pins), ...artifactComponents(pins)];
  const seen = new Set<string>();
  const unique = components.filter((component) => {
    const key = `${component.name}|${component.version}|${component.sha256 ?? ""}|${component.sha512 ?? ""}`;
    if (seen.has(key)) return false;
    seen.add(key);
    return true;
  });
  return unique.sort(
    (left, right) =>
      left.name.localeCompare(right.name) ||
      left.version.localeCompare(right.version) ||
      (left.sha256 ?? "").localeCompare(right.sha256 ?? "") ||
      (left.sha512 ?? "").localeCompare(right.sha512 ?? ""),
  );
}

function cyclonedx(root: string, components: readonly Component[]): unknown {
  const app = { type: "application", name: "cms-learn", version: rootVersion(root) };
  return {
    bomFormat: "CycloneDX",
    specVersion: "1.6",
    version: 1,
    metadata: {
      tools: [{ vendor: "cms-learn", name: "cms-learn-sbom", version: "1" }],
      component: app,
    },
    components: components.map((component) => ({
      type: component.type,
      "bom-ref": `${component.purl}#${component.sha256 ?? component.sha512 ?? component.version}`,
      name: component.name,
      version: component.version,
      purl: component.purl,
      licenses: [{ expression: component.license }],
      ...(component.sha256 === null && component.sha512 === null
        ? {}
        : {
            hashes: [
              ...(component.sha256 === null ? [] : [{ alg: "SHA-256", content: component.sha256 }]),
              ...(component.sha512 === null ? [] : [{ alg: "SHA-512", content: component.sha512 }]),
            ],
          }),
      properties: [
        { name: "cms-learn:source", value: component.source },
        { name: "cms-learn:used-for", value: component.description },
        { name: "cms-learn:digest-pinned", value: String(component.sha256 !== null || component.sha512 !== null) },
        ...(component.licenseNote === null ? [] : [{ name: "cms-learn:license-note", value: component.licenseNote }]),
      ],
    })),
  };
}

const spdxId = (component: Component): string => {
  const digest = component.sha256 ?? component.sha512;
  const suffix = digest === null ? "" : `-${digest.slice(0, 8)}`;
  return `SPDXRef-${component.name}-${component.version}${suffix}`.replace(/[^A-Za-z0-9.-]/g, "-");
};

function spdx(root: string, components: readonly Component[]): unknown {
  const appId = "SPDXRef-cms-learn";
  return {
    spdxVersion: "SPDX-2.3",
    dataLicense: "CC0-1.0",
    SPDXID: "SPDXRef-DOCUMENT",
    name: "cms-learn",
    documentNamespace: "https://cms-learn.invalid/spdx/cms-learn",
    creationInfo: {
      created: "1970-01-01T00:00:00Z",
      creators: ["Tool: cms-learn-sbom-1"],
    },
    packages: [
      {
        SPDXID: appId,
        name: "cms-learn",
        versionInfo: rootVersion(root),
        downloadLocation: "NOASSERTION",
        filesAnalyzed: false,
        licenseConcluded: "NOASSERTION",
        licenseDeclared: "NOASSERTION",
      },
      ...components.map((component) => ({
        SPDXID: spdxId(component),
        name: component.name,
        versionInfo: component.version,
        downloadLocation: component.source.startsWith("http") ? component.source : "NOASSERTION",
        filesAnalyzed: false,
        licenseConcluded: component.license,
        licenseDeclared: component.license,
        ...(component.sha256 === null && component.sha512 === null
          ? {}
          : {
              checksums: [
                ...(component.sha256 === null ? [] : [{ algorithm: "SHA256", checksumValue: component.sha256 }]),
                ...(component.sha512 === null ? [] : [{ algorithm: "SHA512", checksumValue: component.sha512 }]),
              ],
            }),
        comment: [
          component.source.startsWith("http")
            ? `source: ${component.source}`
            : `source: ${component.source} (${component.sha256 === null && component.sha512 === null ? "not digest-pinned" : "digest-pinned"})`,
          ...(component.licenseNote === null ? [] : [`licence note: ${component.licenseNote}`]),
        ].join("; "),
      })),
    ],
    relationships: [
      { spdxElementId: "SPDXRef-DOCUMENT", relationshipType: "DESCRIBES", relatedSpdxElement: appId },
      ...components.map((component) => ({ spdxElementId: appId, relationshipType: "CONTAINS", relatedSpdxElement: spdxId(component) })),
    ],
  };
}

export function renderSbom(root: string): { cyclonedx: string; spdx: string; components: number } {
  const components = collectComponents(root);
  return {
    cyclonedx: `${JSON.stringify(cyclonedx(root, components), null, 2)}\n`,
    spdx: `${JSON.stringify(spdx(root, components), null, 2)}\n`,
    components: components.length,
  };
}

function optionRoot(argv: readonly string[]): string {
  const index = argv.indexOf("--root");
  return index >= 0 && argv[index + 1] !== undefined ? argv[index + 1] : process.cwd();
}

function main(argv: readonly string[]): number {
  const root = optionRoot(argv);
  let rendered: { cyclonedx: string; spdx: string; components: number };
  try {
    rendered = renderSbom(root);
  } catch (error) {
    console.error(`sbom FAILED: ${error instanceof Error ? error.message : String(error)}`);
    return 1;
  }
  const dir = join(root, SBOM_DIR);
  const cdxPath = join(dir, CYCLONEDX);
  const spdxPath = join(dir, SPDX);
  if (argv.includes("--check")) {
    const problems: string[] = [];
    if (!existsSync(cdxPath) || readFileSync(cdxPath, "utf8") !== rendered.cyclonedx) problems.push(`${SBOM_DIR}/${CYCLONEDX} is stale; regenerate with bun run tools/bench/supply-chain/generate-sbom.ts --write`);
    if (!existsSync(spdxPath) || readFileSync(spdxPath, "utf8") !== rendered.spdx) problems.push(`${SBOM_DIR}/${SPDX} is stale; regenerate with bun run tools/bench/supply-chain/generate-sbom.ts --write`);
    if (problems.length > 0) {
      for (const problem of problems) console.error(`  - ${problem}`);
      return 1;
    }
    console.log(`  ${rendered.components} SBOM component(s): CycloneDX 1.6 and SPDX 2.3 match pins.json, the compose images and every Dockerfile base image`);
    return 0;
  }
  mkdirSync(dir, { recursive: true });
  writeFileSync(cdxPath, rendered.cyclonedx);
  writeFileSync(spdxPath, rendered.spdx);
  console.log(`sbom: wrote ${rendered.components} component(s) to ${SBOM_DIR}/${CYCLONEDX} and ${SBOM_DIR}/${SPDX}`);
  return 0;
}

if (import.meta.main) process.exitCode = main(process.argv.slice(2));
