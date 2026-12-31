#!/usr/bin/env bun

import { mkdirSync, readdirSync, readFileSync, writeFileSync, existsSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';

const SERVICES = ['auth', 'control', 'bank', 'classroom', 'submission', 'generator'] as const;
type ServiceName = (typeof SERVICES)[number];

interface ColumnInfo {
  name: string;
  sqlType: string;
  ordinal: number;
  isNullable: boolean;
  hasDefault: boolean;
  isArray: boolean;
}

interface TableInfo {
  schema: string;
  name: string;
  qualifiedName: string;
  isPartitioned: boolean;
  columns: ColumnInfo[];
  requiredInsertColumns: string[];
}

const TABLE_CONSTRAINT_KEYWORDS = new Set([
  'constraint',
  'primary',
  'foreign',
  'unique',
  'check',
  'exclude',
  'like',
]);

const COLUMN_STOP_KEYWORDS = new Set([
  'not',
  'null',
  'default',
  'primary',
  'references',
  'unique',
  'check',
  'generated',
  'constraint',
  'collate',
]);

function parseArgs(argv: string[]): { root: string; check: boolean } {
  let root = resolve(import.meta.dir, '..', '..');
  let check = false;
  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === '--check') {
      check = true;
    } else if (arg === '--root') {
      const next = argv[i + 1];
      if (!next) {
        throw new Error('sync.ts: --root requires a directory path');
      }
      root = resolve(next);
      i += 1;
    } else {
      throw new Error(`sync.ts: unknown argument: ${arg}`);
    }
  }
  return { root, check };
}

function extractMigrateUp(sql: string, sourcePath: string): string {
  const upMatch = /^--\s*migrate:up\s*$/m.exec(sql);
  if (!upMatch) {
    throw new Error(`${sourcePath}: missing '-- migrate:up' marker`);
  }
  const afterUp = sql.slice(upMatch.index + upMatch[0].length);
  const downMatch = /^--\s*migrate:down\s*$/m.exec(afterUp);
  if (!downMatch) {
    throw new Error(`${sourcePath}: missing '-- migrate:down' marker`);
  }
  return afterUp.slice(0, downMatch.index).trim();
}

function stripSqlCommentsAndPreserveStrings(sql: string): string {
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

function splitTopLevelCommas(body: string): string[] {
  const parts: string[] = [];
  let depth = 0;
  let inSingleQuote = false;
  let start = 0;
  for (let i = 0; i < body.length; i += 1) {
    const ch = body[i];
    if (inSingleQuote) {
      if (ch === "'") {
        if (body[i + 1] === "'") {
          i += 1;
        } else {
          inSingleQuote = false;
        }
      }
      continue;
    }
    if (ch === "'") {
      inSingleQuote = true;
    } else if (ch === '(') {
      depth += 1;
    } else if (ch === ')') {
      depth -= 1;
    } else if (ch === ',' && depth === 0) {
      parts.push(body.slice(start, i));
      start = i + 1;
    }
  }
  parts.push(body.slice(start));
  return parts;
}

function tokenizeLine(raw: string): string[] {
  const tokens: string[] = [];
  let i = 0;
  while (i < raw.length) {
    while (i < raw.length && /\s/.test(raw[i])) {
      i += 1;
    }
    if (i >= raw.length) {
      break;
    }
    if (raw[i] === '(') {
      let depth = 1;
      const start = i;
      i += 1;
      while (i < raw.length && depth > 0) {
        if (raw[i] === '(') depth += 1;
        else if (raw[i] === ')') depth -= 1;
        i += 1;
      }
      tokens.push(raw.slice(start, i));
      continue;
    }
    if (raw[i] === "'") {
      const start = i;
      i += 1;
      while (i < raw.length) {
        if (raw[i] === "'") {
          if (raw[i + 1] === "'") {
            i += 2;
            continue;
          }
          i += 1;
          break;
        }
        i += 1;
      }
      tokens.push(raw.slice(start, i));
      continue;
    }
    const start = i;
    while (i < raw.length && !/\s/.test(raw[i]) && raw[i] !== '(' && raw[i] !== ')') {
      i += 1;
    }
    tokens.push(raw.slice(start, i));
  }
  return tokens;
}

function unquoteIdent(ident: string): string {
  const trimmed = ident.trim();
  if (trimmed.startsWith('"') && trimmed.endsWith('"') && trimmed.length >= 2) {
    return trimmed.slice(1, -1);
  }
  return trimmed;
}

function parseColumnTokens(trimmed: string): ColumnInfo | null {
  const tokens = tokenizeLine(trimmed);
  if (tokens.length === 0) {
    return null;
  }
  const firstLower = unquoteIdent(tokens[0]).toLowerCase();
  if (TABLE_CONSTRAINT_KEYWORDS.has(firstLower)) {
    return null;
  }
  const colName = unquoteIdent(tokens[0]);
  const typeTokens: string[] = [];
  let idx = 1;
  while (idx < tokens.length) {
    const lower = tokens[idx].toLowerCase();
    if (COLUMN_STOP_KEYWORDS.has(lower)) {
      break;
    }
    typeTokens.push(tokens[idx]);
    idx += 1;
  }
  const sqlType = typeTokens.join(' ').replace(/\s+/g, ' ').trim();
  const rest = tokens.slice(idx).join(' ');
  const hasNotNull = /\bNOT\s+NULL\b/i.test(rest);
  const hasPrimaryKey = /\bPRIMARY\s+KEY\b/i.test(rest);
  const hasGenerated = /\bGENERATED\b/i.test(rest);
  const hasDefault = /\bDEFAULT\b/i.test(rest) || hasGenerated;
  const isNullable = !(hasNotNull || hasPrimaryKey || hasGenerated);
  const isArray = sqlType.endsWith('[]');
  return {
    name: colName,
    sqlType,
    ordinal: 0,
    isNullable,
    hasDefault,
    isArray,
  };
}

function applyAlterColumns(clean: string, tables: TableInfo[]): void {
  const alterRe =
    /\bALTER\s+TABLE\s+(?:ONLY\s+)?([A-Za-z_"][A-Za-z0-9_"]*(?:\.[A-Za-z_"][A-Za-z0-9_"]*)?)\s+([\s\S]*?);/gi;
  let match: RegExpExecArray | null;
  while ((match = alterRe.exec(clean)) !== null) {
    const parts = match[1].split('.').map(unquoteIdent);
    const schema = parts.length === 2 ? parts[0] : 'public';
    const name = parts.length === 2 ? parts[1] : parts[0];
    const table = tables.find((entry) => entry.schema === schema && entry.name === name);
    if (!table) {
      continue;
    }
    for (const clause of splitTopLevelCommas(match[2])) {
      const trimmed = clause.trim();
      const dropColumn =
        /^DROP\s+(?:COLUMN\s+)?(?:IF\s+EXISTS\s+)?([A-Za-z_"][A-Za-z0-9_"]*)(?:\s+(?:CASCADE|RESTRICT))?$/i.exec(
          trimmed,
        );
      if (dropColumn) {
        const dropped = unquoteIdent(dropColumn[1]);
        table.columns = table.columns.filter((entry) => entry.name !== dropped);
        table.requiredInsertColumns = table.requiredInsertColumns.filter((name) => name !== dropped);
        table.columns.forEach((entry, index) => {
          entry.ordinal = index;
        });
        continue;
      }
      const addColumn = /^ADD\s+(?:COLUMN\s+)?(?:IF\s+NOT\s+EXISTS\s+)?([\s\S]+)$/i.exec(trimmed);
      if (!addColumn) {
        continue;
      }
      const definition = addColumn[1].trim();
      if (/^(CONSTRAINT|PRIMARY|FOREIGN|UNIQUE|CHECK|EXCLUDE)\b/i.test(definition)) {
        continue;
      }
      const column = parseColumnTokens(definition);
      if (!column || table.columns.some((entry) => entry.name === column.name)) {
        continue;
      }
      column.ordinal = table.columns.length;
      table.columns.push(column);
      if (!column.isNullable && !column.hasDefault) {
        table.requiredInsertColumns.push(column.name);
      }
    }
  }
}

function parseCreateTables(upSql: string): TableInfo[] {
  const clean = stripSqlCommentsAndPreserveStrings(upSql);
  const tables: TableInfo[] = [];
  const createRe =
    /\bCREATE\s+TABLE\s+(?:IF\s+NOT\s+EXISTS\s+)?([A-Za-z_"][A-Za-z0-9_"]*(?:\.[A-Za-z_"][A-Za-z0-9_"]*)?)\s*(?!PARTITION\s+OF)\(/gi;

  let match: RegExpExecArray | null;
  while ((match = createRe.exec(clean)) !== null) {
    const rawName = match[1];
    const openParenIdx = match.index + match[0].length - 1;
    let depth = 0;
    let closeParenIdx = -1;
    let inSingleQuote = false;
    for (let i = openParenIdx; i < clean.length; i += 1) {
      const ch = clean[i];
      if (inSingleQuote) {
        if (ch === "'") {
          if (clean[i + 1] === "'") {
            i += 1;
          } else {
            inSingleQuote = false;
          }
        }
        continue;
      }
      if (ch === "'") {
        inSingleQuote = true;
      } else if (ch === '(') {
        depth += 1;
      } else if (ch === ')') {
        depth -= 1;
        if (depth === 0) {
          closeParenIdx = i;
          break;
        }
      }
    }
    if (closeParenIdx === -1) {
      throw new Error(`unterminated CREATE TABLE body for ${rawName}`);
    }

    const semiIdx = clean.indexOf(';', closeParenIdx + 1);
    const tail = semiIdx === -1 ? clean.slice(closeParenIdx + 1) : clean.slice(closeParenIdx + 1, semiIdx);
    const isPartitioned = /\bPARTITION\s+BY\b/i.test(tail);

    const nameParts = rawName.split('.').map(unquoteIdent);
    const schema = nameParts.length === 2 ? nameParts[0] : 'public';
    const name = nameParts.length === 2 ? nameParts[1] : nameParts[0];
    const qualifiedName = `${schema}.${name}`;

    const body = clean.slice(openParenIdx + 1, closeParenIdx);
    const items = splitTopLevelCommas(body);
    const columns: ColumnInfo[] = [];
    const requiredInsertColumns: string[] = [];

    for (const item of items) {
      const trimmed = item.trim();
      if (!trimmed) {
        continue;
      }
      const column = parseColumnTokens(trimmed);
      if (!column) {
        continue;
      }
      column.ordinal = columns.length;
      columns.push(column);
      if (!column.isNullable && !column.hasDefault) {
        requiredInsertColumns.push(column.name);
      }
    }

    tables.push({
      schema,
      name,
      qualifiedName,
      isPartitioned,
      columns,
      requiredInsertColumns,
    });
  }

  applyAlterColumns(clean, tables);
  tables.sort((a, b) => a.qualifiedName.localeCompare(b.qualifiedName));
  return tables;
}

function toPascalCase(snake: string): string {
  return snake
    .split(/[^A-Za-z0-9]+/)
    .filter(Boolean)
    .map((part) => part[0].toUpperCase() + part.slice(1).toLowerCase())
    .join('');
}

function escapeCppString(value: string): string {
  return value.replace(/\\/g, '\\\\').replace(/"/g, '\\"');
}

function renderHeader(service: ServiceName, source: string, tables: TableInfo[]): string {
  const lines: string[] = [
    '#pragma once',
    '',
    `// Generated by tools/schema-sync/sync.ts from ${source}.`,
    '// Do not edit by hand; run `bun run tools/schema-sync/sync.ts` and verify with `--check`.',
    '',
    '#include <array>',
    '#include <cstddef>',
    '#include <string_view>',
    '',
    '#ifndef CMS_DB_SERVICES_DESCRIPTOR_TYPES_DEFINED',
    '#define CMS_DB_SERVICES_DESCRIPTOR_TYPES_DEFINED',
    'namespace cms::db::services {',
    '',
    '/// @brief Column metadata emitted from the service migration DDL.',
    'struct ColumnDescriptor {',
    '  std::string_view name;',
    '  std::string_view sql_type;',
    '  std::size_t ordinal;',
    '  bool is_nullable;',
    '  bool has_default;',
    '  bool is_array;',
    '};',
    '',
    '/// @brief Table metadata emitted from the service migration DDL.',
    'struct TableDescriptor {',
    '  std::string_view schema;',
    '  std::string_view name;',
    '  std::string_view qualified_name;',
    '  bool is_partitioned;',
    '};',
    '',
    '}  // namespace cms::db::services',
    '#endif',
    '',
    `namespace cms::db::services::${service} {`,
    '',
  ];

  const tableEntries: string[] = [];

  for (const table of tables) {
    const structName = toPascalCase(table.name);
    const inSubNamespace = table.schema !== 'public';
    const refPrefix = inSubNamespace ? `${table.schema}::${structName}` : structName;
    if (inSubNamespace) {
      lines.push(`namespace ${table.schema} {`);
      lines.push('');
    }

    const reqList = table.requiredInsertColumns.join(', ');
    lines.push(`// sqlpp23 compatibility: table = "${table.qualifiedName}", required_insert_columns = [${reqList}]`);
    lines.push(`struct ${structName} {`);
    lines.push(`  static constexpr std::string_view SCHEMA = "${escapeCppString(table.schema)}";`);
    lines.push(`  static constexpr std::string_view NAME = "${escapeCppString(table.name)}";`);
    lines.push(`  static constexpr std::string_view QUALIFIED_NAME = "${escapeCppString(table.qualifiedName)}";`);
    lines.push(`  static constexpr bool IS_PARTITIONED = ${table.isPartitioned ? 'true' : 'false'};`);
    lines.push('');

    const colRefs: string[] = [];
    for (const col of table.columns) {
      const colStruct = toPascalCase(col.name);
      colRefs.push(`${colStruct}::DESCRIPTOR`);
      lines.push(
        `  // sqlpp23 compatibility: sql_name = "${col.name}", sql_type = "${col.sqlType}", nullable = ${col.isNullable ? 'true' : 'false'}, has_default = ${col.hasDefault ? 'true' : 'false'}`
      );
      lines.push(`  struct ${colStruct} {`);
      lines.push(`    static constexpr std::string_view NAME = "${escapeCppString(col.name)}";`);
      lines.push(`    static constexpr std::string_view SQL_TYPE = "${escapeCppString(col.sqlType)}";`);
      lines.push(`    static constexpr std::size_t ORDINAL = ${col.ordinal};`);
      lines.push(`    static constexpr bool IS_NULLABLE = ${col.isNullable ? 'true' : 'false'};`);
      lines.push(`    static constexpr bool HAS_DEFAULT = ${col.hasDefault ? 'true' : 'false'};`);
      lines.push(`    static constexpr bool IS_ARRAY = ${col.isArray ? 'true' : 'false'};`);
      lines.push(
        '    static constexpr ColumnDescriptor DESCRIPTOR{NAME, SQL_TYPE, ORDINAL, IS_NULLABLE, HAS_DEFAULT, IS_ARRAY};'
      );
      lines.push('  };');
    }

    lines.push('');
    lines.push(
      `  static constexpr std::array<ColumnDescriptor, ${table.columns.length}> COLUMNS{`
    );
    lines.push(`      ${colRefs.join(',\n      ')},`);
    lines.push('  };');
    lines.push(
      '  static constexpr TableDescriptor DESCRIPTOR{SCHEMA, NAME, QUALIFIED_NAME, IS_PARTITIONED};'
    );
    lines.push('};');
    lines.push('');

    if (inSubNamespace) {
      lines.push(`}  // namespace ${table.schema}`);
      lines.push('');
    }
    tableEntries.push(`${refPrefix}::DESCRIPTOR`);
  }

  lines.push(`inline constexpr std::array<TableDescriptor, ${tables.length}> TABLES{`);
  for (const entry of tableEntries) {
    lines.push(`    ${entry},`);
  }
  lines.push('};');
  lines.push('');
  lines.push(`}  // namespace cms::db::services::${service}`);
  lines.push('');
  return lines.join('\n');
}

function renderSchemaSql(source: string, upSql: string): string {
  return [
    `-- Generated by tools/schema-sync/sync.ts from ${source}.`,
    '-- Do not edit by hand; run `bun run tools/schema-sync/sync.ts` and verify with `--check`.',
    '',
    upSql,
    '',
  ].join('\n');
}

function main(): void {
  const { root, check } = parseArgs(process.argv.slice(2));
  const drifts: string[] = [];
  let totalTables = 0;

  for (const service of SERVICES) {
    const migrationsDir = join(root, 'services', service, 'migrations');
    const initialPath = join(migrationsDir, '0001_init.sql');
    if (!existsSync(initialPath)) {
      throw new Error(`missing migration file: ${initialPath}`);
    }
    const migrationFiles = readdirSync(migrationsDir)
      .filter((name) => /^\d+_.*\.sql$/.test(name))
      .sort();
    const upParts = migrationFiles.map((name) => {
      const path = join(migrationsDir, name);
      return extractMigrateUp(readFileSync(path, 'utf8'), path);
    });
    const upSql = upParts.join('\n\n');
    const source =
      migrationFiles.length === 1
        ? `services/${service}/migrations/${migrationFiles[0]}`
        : `services/${service}/migrations/{${migrationFiles.join(', ')}}`;
    const tables = parseCreateTables(upSql);
    totalTables += tables.length;

    const schemaSqlPath = join(root, 'services', service, 'schema.sql');
    const expectedSchemaSql = renderSchemaSql(source, upSql);

    const headerPath = join(root, 'db', 'include', 'cms', 'db', 'services', `${service}_tables.hpp`);
    const expectedHeader = renderHeader(service, source, tables);

    if (check) {
      if (!existsSync(schemaSqlPath)) {
        drifts.push(`missing: services/${service}/schema.sql`);
      } else if (readFileSync(schemaSqlPath, 'utf8') !== expectedSchemaSql) {
        drifts.push(`drifted: services/${service}/schema.sql`);
      }

      if (!existsSync(headerPath)) {
        drifts.push(`missing: db/include/cms/db/services/${service}_tables.hpp`);
      } else if (readFileSync(headerPath, 'utf8') !== expectedHeader) {
        drifts.push(`drifted: db/include/cms/db/services/${service}_tables.hpp`);
      }
    } else {
      mkdirSync(dirname(schemaSqlPath), { recursive: true });
      writeFileSync(schemaSqlPath, expectedSchemaSql, 'utf8');
      mkdirSync(dirname(headerPath), { recursive: true });
      writeFileSync(headerPath, expectedHeader, 'utf8');
    }
  }

  if (check) {
    if (drifts.length > 0) {
      for (const drift of drifts) {
        console.error(`schema-sync FAILED: ${drift}`);
      }
      process.exit(1);
    }
    console.log(`schema-sync --check OK: ${SERVICES.length} services, ${totalTables} tables in sync`);
  } else {
    console.log(`schema-sync OK: generated ${SERVICES.length} schema.sql and header files (${totalTables} tables)`);
  }
}

main();
