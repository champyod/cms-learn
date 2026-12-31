#!/usr/bin/env bun

import { existsSync, readdirSync, readFileSync } from 'node:fs';
import { join, relative, resolve } from 'node:path';
import { spawnSync } from 'node:child_process';

const SERVICES = ['auth', 'control', 'bank', 'classroom', 'submission', 'generator'] as const;
const SHARED_INFRA_TABLES = new Set(['idempotency_keys', 'outbox_events']);
const SERVICE_DBS = new Set(SERVICES.map((svc) => `cms_${svc}`));

interface Violation {
  file: string;
  line: number;
  rule: string;
  detail: string;
}

function parseArgs(argv: string[]): { root: string } {
  let root = resolve(import.meta.dir, '..', '..');
  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === '--root') {
      const next = argv[i + 1];
      if (!next) {
        throw new Error('lint-sql.ts: --root requires a directory path');
      }
      root = resolve(next);
      i += 1;
    } else {
      throw new Error(`lint-sql.ts: unknown argument: ${arg}`);
    }
  }
  return { root };
}

function stripCommentsKeepLines(sql: string): string {
  let out = '';
  let i = 0;
  while (i < sql.length) {
    const ch = sql[i];
    const next = sql[i + 1];
    if (ch === '-' && next === '-') {
      while (i < sql.length && sql[i] !== '\n') {
        i += 1;
      }
      continue;
    }
    if (ch === '/' && next === '*') {
      i += 2;
      while (i < sql.length && !(sql[i] === '*' && sql[i + 1] === '/')) {
        if (sql[i] === '\n') {
          out += '\n';
        }
        i += 1;
      }
      i += 2;
      continue;
    }
    if (ch === "'") {
      out += ch;
      i += 1;
      while (i < sql.length) {
        out += sql[i];
        if (sql[i] === "'") {
          if (sql[i + 1] === "'") {
            out += sql[i + 1];
            i += 2;
            continue;
          }
          i += 1;
          break;
        }
        i += 1;
      }
      continue;
    }
    if (ch === '$') {
      const tagMatch = /^\$[A-Za-z0-9_]*\$/.exec(sql.slice(i));
      if (tagMatch) {
        const tag = tagMatch[0];
        const end = sql.indexOf(tag, i + tag.length);
        if (end !== -1) {
          out += sql.slice(i, end + tag.length);
          i = end + tag.length;
          continue;
        }
      }
    }
    out += ch;
    i += 1;
  }
  return out;
}

function lineOfIndex(text: string, index: number): number {
  let line = 1;
  for (let i = 0; i < index && i < text.length; i += 1) {
    if (text[i] === '\n') {
      line += 1;
    }
  }
  return line;
}

function statementEnd(code: string, start: number): number {
  let inString = false;
  for (let i = start; i < code.length; i += 1) {
    if (code[i] === "'") {
      if (inString && code[i + 1] === "'") {
        i += 1;
        continue;
      }
      inString = !inString;
      continue;
    }
    if (!inString && code[i] === ';') {
      return i;
    }
  }
  return code.length;
}

function migrationNumber(filename: string): number {
  const match = /^(\d+)_/.exec(filename);
  if (!match) {
    return 0;
  }
  return Number.parseInt(match[1], 10);
}

function collectCreatedTables(code: string): Set<string> {
  const found = new Set<string>();
  const re =
    /\bCREATE\s+TABLE\s+(?:IF\s+NOT\s+EXISTS\s+)?([A-Za-z_"][A-Za-z0-9_"]*(?:\.[A-Za-z_"][A-Za-z0-9_"]*)?)/gi;
  let match: RegExpExecArray | null;
  while ((match = re.exec(code)) !== null) {
    const raw = match[1].replace(/"/g, '').toLowerCase();
    found.add(raw);
    const parts = raw.split('.');
    found.add(parts[parts.length - 1]);
  }
  return found;
}

function lintCommonSql(relPath: string, code: string, violations: Violation[]): void {
  const defaultPrivRe = /\bALTER\s+DEFAULT\s+PRIVILEGES\b/gi;
  let match: RegExpExecArray | null;
  while ((match = defaultPrivRe.exec(code)) !== null) {
    violations.push({
      file: relPath,
      line: lineOfIndex(code, match.index),
      rule: 'no-alter-default-privileges',
      detail: 'active ALTER DEFAULT PRIVILEGES is forbidden; grant explicitly per object',
    });
  }

  const hardcodedPasswordRe = /\bPASSWORD\s+(?:[eE]?'[^']*'|\$[^$]*\$[^$]*\$[^$]*\$)/gi;
  while ((match = hardcodedPasswordRe.exec(code)) !== null) {
    violations.push({
      file: relPath,
      line: lineOfIndex(code, match.index),
      rule: 'no-hardcoded-password',
      detail: 'hardcoded password literal detected; use psql variable substitution',
    });
  }
}

function runSquawkIfPresent(files: string[], violations: Violation[]): boolean {
  const probe = spawnSync('which', ['squawk'], { encoding: 'utf8' });
  if (probe.status !== 0) {
    return false;
  }
  const result = spawnSync('squawk', files, { encoding: 'utf8' });
  if (result.status !== 0) {
    violations.push({
      file: 'squawk',
      line: 1,
      rule: 'squawk',
      detail: (result.stderr || result.stdout || 'squawk exited non-zero').trim(),
    });
  }
  return true;
}

function main(): void {
  const { root } = parseArgs(process.argv.slice(2));
  const violations: Violation[] = [];
  const filesToLint: string[] = [];

  const rolesPath = join(root, 'deploy', 'postgres', 'roles.sql');
  if (!existsSync(rolesPath)) {
    throw new Error(`lint-sql.ts: missing ${rolesPath}`);
  }
  filesToLint.push(rolesPath);
  const rolesRaw = readFileSync(rolesPath, 'utf8');
  const rolesCode = stripCommentsKeepLines(rolesRaw);
  const rolesRel = relative(root, rolesPath);
  lintCommonSql(rolesRel, rolesCode, violations);

  const forbiddenRoleRe = /\bCREATE\s+(ROLE|USER)\s+("(?:[^"]|"")*"|[A-Za-z0-9_]+)/gi;
  let roleMatch: RegExpExecArray | null;
  while ((roleMatch = forbiddenRoleRe.exec(rolesCode)) !== null) {
    const roleName = (roleMatch[2] ?? '').replace(/^"|"$/g, '').replace(/""/g, '"');
    if (!/(gateway|judge)/i.test(roleName)) {
      continue;
    }
    const statement = rolesCode.slice(roleMatch.index, statementEnd(rolesCode, roleMatch.index));
    const kind = (roleMatch[1] ?? '').toUpperCase();
    const canLogin =
      /\bLOGIN\b/i.test(statement) || (kind === 'USER' && !/\bNOLOGIN\b/i.test(statement));
    if (!canLogin) {
      continue;
    }
    violations.push({
      file: rolesRel,
      line: lineOfIndex(rolesCode, roleMatch.index),
      rule: 'no-gateway-or-judge-role',
      detail: `forbidden DB role '${roleName}' can log in; gateway and judge hold no database credentials`,
    });
  }

  const serviceMigrations = new Map<string, { file: string; raw: string; code: string; upRaw: string; upCode: string }[]>();
  const tableOwners = new Map<string, Set<string>>();

  for (const service of SERVICES) {
    const migDir = join(root, 'services', service, 'migrations');
    if (!existsSync(migDir)) {
      violations.push({
        file: relative(root, migDir),
        line: 1,
        rule: 'missing-migrations-dir',
        detail: `migrations directory missing for service '${service}'`,
      });
      continue;
    }
    const entries = readdirSync(migDir)
      .filter((name) => name.endsWith('.sql'))
      .sort();

    const list: { file: string; raw: string; code: string; upRaw: string; upCode: string }[] = [];
    for (const name of entries) {
      const fullPath = join(migDir, name);
      filesToLint.push(fullPath);
      const relPath = relative(root, fullPath);
      const raw = readFileSync(fullPath, 'utf8');
      const code = stripCommentsKeepLines(raw);

      const upMatch = /^--\s*migrate:up\s*$/m.exec(raw);
      const downMatch = /^--\s*migrate:down\s*$/m.exec(raw);
      if (!upMatch) {
        violations.push({
          file: relPath,
          line: 1,
          rule: 'missing-migrate-up',
          detail: "missing '-- migrate:up' marker",
        });
      }
      if (!downMatch) {
        violations.push({
          file: relPath,
          line: 1,
          rule: 'missing-migrate-down',
          detail: "missing '-- migrate:down' marker",
        });
      }
      if (upMatch && downMatch && downMatch.index < upMatch.index) {
        violations.push({
          file: relPath,
          line: lineOfIndex(raw, downMatch.index),
          rule: 'migrate-marker-order',
          detail: "'-- migrate:down' appears before '-- migrate:up'",
        });
      }

      const upRaw =
        upMatch && downMatch && downMatch.index > upMatch.index
          ? raw.slice(upMatch.index + upMatch[0].length, downMatch.index)
          : raw;
      const upCode = stripCommentsKeepLines(upRaw);

      lintCommonSql(relPath, code, violations);

      const created = collectCreatedTables(upCode);
      for (const tbl of created) {
        if (SHARED_INFRA_TABLES.has(tbl)) {
          continue;
        }
        let owners = tableOwners.get(tbl);
        if (!owners) {
          owners = new Set<string>();
          tableOwners.set(tbl, owners);
        }
        owners.add(service);
      }

      const num = migrationNumber(name);
      if (num > 1) {
        const idxRe =
          /\bCREATE\s+(?:UNIQUE\s+)?INDEX\s+(?!CONCURRENTLY\b)(?:IF\s+NOT\s+EXISTS\s+)?(?:[A-Za-z0-9_."]+\s+)?ON\s+(?:ONLY\s+)?([A-Za-z0-9_."]+)/gi;
        let idxMatch: RegExpExecArray | null;
        while ((idxMatch = idxRe.exec(upCode)) !== null) {
          const target = idxMatch[1].replace(/"/g, '').toLowerCase();
          const bare = target.split('.').pop() ?? target;
          if (!created.has(target) && !created.has(bare)) {
            violations.push({
              file: relPath,
              line: lineOfIndex(upCode, idxMatch.index),
              rule: 'require-concurrent-index',
              detail: `non-concurrent index creation on existing table '${idxMatch[1]}' in migration > 0001`,
            });
          }
        }
      }

      list.push({ file: relPath, raw, code, upRaw, upCode });
    }
    serviceMigrations.set(service, list);
  }

  for (const [service, list] of serviceMigrations.entries()) {
    let hasOutbox = false;
    for (const mig of list) {
      if (collectCreatedTables(mig.upCode).has('outbox_events')) {
        hasOutbox = true;
      }

      const fkRe =
        /\bREFERENCES\s+([A-Za-z_"][A-Za-z0-9_"]*(?:\.[A-Za-z_"][A-Za-z0-9_"]*){1,2}|[A-Za-z_"][A-Za-z0-9_"]*)/gi;
      let fkMatch: RegExpExecArray | null;
      while ((fkMatch = fkRe.exec(mig.upCode)) !== null) {
        const refTarget = fkMatch[1].replace(/"/g, '').toLowerCase();
        const parts = refTarget.split('.');
        if (parts.length === 3 && SERVICE_DBS.has(parts[0]) && parts[0] !== `cms_${service}`) {
          violations.push({
            file: mig.file,
            line: lineOfIndex(mig.upCode, fkMatch.index),
            rule: 'no-cross-db-fk',
            detail: `cross-database foreign key reference '${fkMatch[1]}'`,
          });
          continue;
        }
        if (parts.length === 2 && SERVICE_DBS.has(parts[0]) && parts[0] !== `cms_${service}`) {
          violations.push({
            file: mig.file,
            line: lineOfIndex(mig.upCode, fkMatch.index),
            rule: 'no-cross-db-fk',
            detail: `cross-database foreign key reference '${fkMatch[1]}'`,
          });
          continue;
        }
        const bare = parts[parts.length - 1];
        const owners = tableOwners.get(bare);
        if (owners && !owners.has(service) && owners.size > 0) {
          violations.push({
            file: mig.file,
            line: lineOfIndex(mig.upCode, fkMatch.index),
            rule: 'no-cross-db-fk',
            detail: `foreign key references table '${bare}' owned by [${[...owners].join(', ')}]`,
          });
        }
      }
    }
    if (!hasOutbox) {
      violations.push({
        file: `services/${service}/migrations`,
        line: 1,
        rule: 'missing-outbox-events',
        detail: `service '${service}' does not create outbox_events table`,
      });
    }
  }

  const squawkRan = runSquawkIfPresent(filesToLint, violations);

  if (violations.length > 0) {
    for (const v of violations) {
      console.error(`${v.file}:${v.line}: [${v.rule}] ${v.detail}`);
    }
    console.error(`lint-sql FAILED: ${violations.length} violation(s) across ${filesToLint.length} file(s)`);
    process.exit(1);
  }

  console.log(
    `lint-sql OK: ${filesToLint.length} file(s) checked, 0 violations (squawk: ${squawkRan ? 'ran' : 'not installed'})`
  );
}

main();
