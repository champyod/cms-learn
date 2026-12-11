// The catalogue questions that need the parsed JSON and the schema, answered from one parse.
//
// check-settings.sh asks check-settings.ts four things: that no secret declares a default, that every
// setting the service reads is declared in the catalogue, and that every catalogue entry — and every key the
// code reads — can actually be stored under deploy/schema/settings.sql. The last question is E2.2: a setting
// declared in code but absent from the schema has no row the service could ever read, and before this check
// nothing noticed. Asking them in separate processes re-read the same 108-entry file each time.
//
// The declarations moved to core/include/cms/settings_defaults.hpp when the judge began reading the same
// list, and the api header became a re-export. A scan of the path a caller names therefore finds nothing and
// would report that as a pass, so the scan follows the include into the core tree and every report states how
// many declarations were actually read: a pass over nothing is not a pass.
import { existsSync, readFileSync } from "node:fs";
import { join, relative } from "node:path";

interface CatalogueEntry {
  key: string;
  kind: string;
  tier: string;
  default: string;
}

interface Catalogue {
  settings: CatalogueEntry[];
}

interface SchemaRules {
  keyPattern: RegExp;
  kinds: Set<string>;
  tiers: Set<string>;
  boolValues: Set<string>;
  intPattern: RegExp;
  intMinimum: bigint;
  intMaximum: bigint;
}

const SECRET_TIER = "secret";
const DECLARATION = /SettingDefault\{"([^"]+)"/g;
const ISSUE = "deploy/schema/settings.sql";
const REPOSITORY = join(import.meta.dir, "..");
const CMS_INCLUDE = /#include\s+<cms\/([^>]+)>/g;

/// Every catalogued key no service reads, with the reason it is catalogued anyway.
///
/// A key in the catalogue and in none of the declarations is a promise an operator can set and nothing
/// honours. Two secrets are that on purpose: a credential committed to a file is a credential in git, so no
/// declaration carries their default, and the job that needs them reads them where it runs. Any other key in
/// this state is a defect, which is why an unlisted one fails the gate rather than passing silently.
const UNREAD_REASONS: Record<string, string> = {
  "backup.offsite_access_key_id":
    "secret tier: a secret may not declare a default, so no declaration names it; the offsite backup surface is not in this tree yet",
  "backup.offsite_secret_access_key":
    "secret tier: a secret may not declare a default, so no declaration names it; the offsite backup surface is not in this tree yet",
};

interface DeclaredDefaults {
  /// The file the declarations were read from, which is not the file a caller may have named.
  source: string;
  keys: string[];
}

function codeDefaultKeys(source: string): string[] {
  return [...source.matchAll(DECLARATION)].map((match) => match[1] ?? "").filter((key) => key !== "");
}

/// The header that actually declares the defaults, starting from the one named on the command line.
///
/// A header with no declaration is followed through its `#include <cms/...>` into the core tree, because that
/// is where the one declaration lives now; the result names the file read, so a report can say what it
/// inspected instead of saying nothing.
function declaringHeader(startPath: string): DeclaredDefaults {
  const visited = new Set<string>();
  const pending = [startPath];
  for (const path of pending) {
    if (visited.has(path) || !existsSync(path)) {
      continue;
    }
    visited.add(path);
    const text = readFileSync(path, "utf8");
    const keys = codeDefaultKeys(text);
    if (keys.length > 0) {
      return { source: path, keys };
    }
    for (const match of text.matchAll(CMS_INCLUDE)) {
      pending.push(join(REPOSITORY, "core", "include", "cms", match[1] ?? ""));
    }
  }
  return { source: startPath, keys: [] };
}

function secretDefaults(entries: CatalogueEntry[]): string[] {
  return entries
    .filter((entry) => entry.tier === SECRET_TIER && entry.default !== "")
    .map((entry) => entry.key);
}

function undeclaredKeys(entries: CatalogueEntry[], keys: readonly string[]): string[] {
  const known = new Set(entries.map((entry) => entry.key));
  return [...new Set(keys.filter((key) => !known.has(key)))];
}

function quoted(text: string): string[] {
  return [...text.matchAll(/'([^']*)'/g)].map((match) => match[1] ?? "");
}

/// The rules are read from the DDL rather than restated here: a schema change that moves a boundary must
/// change this check with it, and a rule whose shape moved is named instead of silently skipped.
function readSchemaRules(directory: string): { rules: SchemaRules | null; failures: string[] } {
  const failures: string[] = [];
  const read = (name: string): string | null => {
    try {
      return readFileSync(join(directory, name), "utf8");
    } catch {
      failures.push(`cannot read ${join(directory, name)}; ${ISSUE} is where a setting row has to fit`);
      return null;
    }
  };
  const settings = read("settings.sql");
  const types = read("types.sql");
  if (settings === null || types === null) {
    return { rules: null, failures };
  }

  const keyShape = /CONSTRAINT settings_key_shape CHECK \(key ~ '([^']+)'\)/.exec(settings);
  const tierType = /CREATE TYPE setting_tier AS ENUM \(([^)]*)\)/.exec(settings);
  const kindType = /CREATE TYPE setting_kind AS ENUM \(([^)]*)\)/.exec(types);
  const boolRule = /WHEN 'bool' THEN value_text IN \(([^)]*)\)/.exec(settings);
  const intRule = /WHEN 'int' THEN\s+CASE\s+WHEN value_text ~ '([^']+)'/.exec(settings);
  const intRange = /value_text::numeric BETWEEN (-?\d+) AND (-?\d+)/.exec(settings);
  if (
    keyShape === null ||
    tierType === null ||
    kindType === null ||
    boolRule === null ||
    intRule === null ||
    intRange === null
  ) {
    failures.push(`${ISSUE} no longer states the rules this check reads: key shape, kind, tier, or value shape`);
    return { rules: null, failures };
  }

  return {
    rules: {
      keyPattern: new RegExp(keyShape[1] ?? ""),
      kinds: new Set(quoted(kindType[1] ?? "")),
      tiers: new Set(quoted(tierType[1] ?? "")),
      boolValues: new Set(quoted(boolRule[1] ?? "")),
      intPattern: new RegExp(intRule[1] ?? ""),
      intMinimum: BigInt(intRange[1] ?? "0"),
      intMaximum: BigInt(intRange[2] ?? "0"),
    },
    failures,
  };
}

function defaultFits(kind: string, value: string, rules: SchemaRules): boolean {
  if (kind === "bool") {
    return rules.boolValues.has(value);
  }
  if (kind === "int") {
    if (!rules.intPattern.test(value)) {
      return false;
    }
    const number = BigInt(value);
    return number >= rules.intMinimum && number <= rules.intMaximum;
  }
  return true;
}

function cannotStore(entry: CatalogueEntry, rules: SchemaRules): string | null {
  if (!rules.keyPattern.test(entry.key)) {
    return `setting "${entry.key}" cannot be stored: its key does not match settings_key_shape`;
  }
  if (!rules.kinds.has(entry.kind)) {
    return `setting "${entry.key}" cannot be stored: kind "${entry.kind}" is not in setting_kind`;
  }
  if (!rules.tiers.has(entry.tier)) {
    return `setting "${entry.key}" cannot be stored: tier "${entry.tier}" is not in setting_tier`;
  }
  if (!defaultFits(entry.kind, entry.default, rules)) {
    return `setting "${entry.key}" cannot be stored: its default "${entry.default}" is not a ${entry.kind} value`;
  }
  return null;
}

function main(): void {
  const [cataloguePath, codeDefaultsPath, schemaDirectory] = process.argv.slice(2);
  if (cataloguePath === undefined) {
    console.error("  usage: check-settings.ts <catalogue.json> [settings_defaults.hpp] [schema dir]");
    process.exit(2);
  }

  const catalogue = JSON.parse(readFileSync(cataloguePath, "utf8")) as Catalogue;
  const failures: string[] = [];
  let unread: string[] = [];

  const secrets = secretDefaults(catalogue.settings);
  if (secrets.length > 0) {
    failures.push(`a secret setting declares a default: ${secrets.join(", ")}`);
  }

  const { rules, failures: schemaFailures } = readSchemaRules(
    schemaDirectory ?? join(import.meta.dir, "..", "deploy", "schema"),
  );
  failures.push(...schemaFailures);

  if (rules !== null) {
    for (const entry of catalogue.settings) {
      const refusal = cannotStore(entry, rules);
      if (refusal !== null) {
        failures.push(refusal);
      }
    }
  }

  let declared: DeclaredDefaults | undefined;
  if (codeDefaultsPath !== undefined) {
    declared = declaringHeader(codeDefaultsPath);
    const keys = declared.keys;
    if (keys.length === 0) {
      // No declaration was read, so the question below was answered by nothing; that is a red, not a pass.
      failures.push(
        `the code-defaults scan read no declaration: ${relative(REPOSITORY, declared.source)} declares no SettingDefault{"..."} and neither does anything it includes`,
      );
    }
    const missing = undeclaredKeys(catalogue.settings, keys);
    if (missing.length > 0) {
      failures.push(`a setting the code reads is not in the catalogue: ${missing.join(", ")}`);
    }
    unread = catalogue.settings
      .map((entry) => entry.key)
      .filter((key) => !keys.includes(key));
    for (const key of unread) {
      if (UNREAD_REASONS[key] === undefined) {
        failures.push(
          `setting "${key}" is catalogued, no service reads it and no reason is recorded for it`,
        );
      }
    }
    for (const key of Object.keys(UNREAD_REASONS)) {
      if (!unread.includes(key)) {
        failures.push(`the recorded reason for "${key}" is stale: a service reads it now`);
      }
    }
    if (rules !== null) {
      for (const key of keys) {
        if (!rules.keyPattern.test(key)) {
          failures.push(
            `setting "${key}" the code reads can never have a row: its key does not match settings_key_shape`,
          );
        }
      }
    }
  }

  if (failures.length > 0) {
    for (const failure of failures) {
      console.error(`  ${failure}`);
    }
    process.exit(1);
  }

  const codeSummary =
    declared === undefined
      ? ""
      : `; the code reads ${declared.keys.length} declared setting(s) in ${relative(REPOSITORY, declared.source)}`;
  const unreadSummary =
    unread.length === 0
      ? "; every catalogued setting is read by a service"
      : `\n  ${unread.length} catalogued setting(s) no service reads, each with its reason:\n${unread
          .map((key) => `    ${key} — ${UNREAD_REASONS[key]}`)
          .join("\n")}`;
  console.log(
    `  ${catalogue.settings.length} setting(s) fit the catalogue, the code and ${ISSUE}${codeSummary}${unreadSummary}`,
  );
}

main();
