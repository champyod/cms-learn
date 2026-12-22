#!/usr/bin/env bun

import { cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { spawnSync } from 'node:child_process';

const repoRoot = resolve(import.meta.dir, '..', '..');
const scratchBase = process.env.TMPDIR || join(process.env.HOME || tmpdir(), '.cache', 'cms-learn-tmp');
mkdirSync(scratchBase, { recursive: true });

interface CaseResult {
  name: string;
  passed: boolean;
  detail: string;
}

function stageTree(prefix: string): string {
  const dir = mkdtempSync(join(scratchBase, `cms-falsify-6db-${prefix}-`));
  mkdirSync(join(dir, 'deploy', 'postgres'), { recursive: true });
  cpSync(join(repoRoot, 'deploy', 'postgres', 'roles.sql'), join(dir, 'deploy', 'postgres', 'roles.sql'));
  cpSync(join(repoRoot, 'services'), join(dir, 'services'), { recursive: true });
  cpSync(join(repoRoot, 'db', 'include', 'cms', 'db', 'services'), join(dir, 'db', 'include', 'cms', 'db', 'services'), {
    recursive: true,
  });
  return dir;
}

function runCmd(cmd: string, args: string[], extraEnv: Record<string, string> = {}) {
  return spawnSync(cmd, args, {
    cwd: repoRoot,
    encoding: 'utf8',
    env: { ...process.env, TMPDIR: scratchBase, ...extraEnv },
  });
}

function checkResult(
  name: string,
  expectedExitZero: boolean,
  result: ReturnType<typeof spawnSync>,
  expectedPattern?: RegExp
): CaseResult {
  const output = `${result.stdout ?? ''}\n${result.stderr ?? ''}`;
  const exitOk = expectedExitZero ? result.status === 0 : result.status !== 0;
  const patternOk = expectedPattern ? expectedPattern.test(output) : true;
  if (exitOk && patternOk) {
    return { name, passed: true, detail: `exit=${result.status}` };
  }
  const snippet = output.trim().split('\n').slice(-4).join(' | ');
  return {
    name,
    passed: false,
    detail: `expected ${expectedExitZero ? 'exit 0' : 'non-zero'}, got exit=${result.status}; ${snippet}`,
  };
}

function main(): void {
  const results: CaseResult[] = [];
  const tempDirs: string[] = [];

  try {
    const cleanDir = stageTree('clean');
    tempDirs.push(cleanDir);
    results.push(
      checkResult(
        'clean control: lint-sql.ts passes',
        true,
        runCmd('bun', ['run', join(repoRoot, 'tools/schema-sync/lint-sql.ts'), '--root', cleanDir])
      )
    );
    results.push(
      checkResult(
        'clean control: sync.ts --check passes',
        true,
        runCmd('bun', ['run', join(repoRoot, 'tools/schema-sync/sync.ts'), '--root', cleanDir, '--check'])
      )
    );
    results.push(
      checkResult(
        'clean control: check-live-6db.sh passes',
        true,
        runCmd('bash', [join(repoRoot, 'tools/schema-sync/check-live-6db.sh')], {
          CMS_LIVE_ROLES_FILE: join(cleanDir, 'deploy', 'postgres', 'roles.sql'),
          CMS_LIVE_SERVICES_DIR: join(cleanDir, 'services'),
          CMS_LIVE_SKIP_CPP_TESTS: '1',
          CMS_WAVE1_DB_TEST_BIN: '/nonexistent-skip-in-falsify',
        })
      )
    );

    const d1Dir = stageTree('defect1-default-privs');
    tempDirs.push(d1Dir);
    const d1Roles = join(d1Dir, 'deploy', 'postgres', 'roles.sql');
    writeFileSync(
      d1Roles,
      `${readFileSync(d1Roles, 'utf8')}\nALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT SELECT ON TABLES TO cms_auth_app;\n`,
      'utf8'
    );
    results.push(
      checkResult(
        'defect 1: active ALTER DEFAULT PRIVILEGES caught by lint-sql.ts',
        false,
        runCmd('bun', ['run', join(repoRoot, 'tools/schema-sync/lint-sql.ts'), '--root', d1Dir]),
        /no-alter-default-privileges/
      )
    );

    const d2Dir = stageTree('defect2-no-audit-trigger');
    tempDirs.push(d2Dir);
    const d2Control = join(d2Dir, 'services', 'control', 'migrations', '0001_init.sql');
    const controlSql = readFileSync(d2Control, 'utf8');
    const patchedControl = controlSql
      .replace(
        /CREATE TRIGGER audit_log_no_mutation[\s\S]*?EXECUTE FUNCTION audit\.audit_log_immutable\(\);/,
        '-- trigger intentionally removed for falsification'
      )
      .replace(/DROP TRIGGER audit_log_no_mutation ON audit\.audit_log;\n?/, '');
    if (patchedControl === controlSql) {
      throw new Error('failed to plant defect 2: audit_log_no_mutation trigger not found');
    }
    writeFileSync(d2Control, patchedControl, 'utf8');
    results.push(
      checkResult(
        'defect 2: removed audit_log_no_mutation trigger caught by check-live-6db.sh',
        false,
        runCmd('bash', [join(repoRoot, 'tools/schema-sync/check-live-6db.sh')], {
          CMS_LIVE_ROLES_FILE: join(d2Dir, 'deploy', 'postgres', 'roles.sql'),
          CMS_LIVE_SERVICES_DIR: join(d2Dir, 'services'),
          CMS_LIVE_SKIP_CPP_TESTS: '1',
          CMS_WAVE1_DB_TEST_BIN: '/nonexistent-skip-in-falsify',
        }),
        /audit_log_no_mutation/
      )
    );

    const d3Dir = stageTree('defect3-cross-db-grant');
    tempDirs.push(d3Dir);
    const d3Roles = join(d3Dir, 'deploy', 'postgres', 'roles.sql');
    writeFileSync(
      d3Roles,
      `${readFileSync(d3Roles, 'utf8')}\nGRANT CONNECT ON DATABASE cms_bank TO cms_auth_app;\n`,
      'utf8'
    );
    results.push(
      checkResult(
        'defect 3: cross-DB CONNECT grant leak caught by check-live-6db.sh',
        false,
        runCmd('bash', [join(repoRoot, 'tools/schema-sync/check-live-6db.sh')], {
          CMS_LIVE_ROLES_FILE: d3Roles,
          CMS_LIVE_SERVICES_DIR: join(d3Dir, 'services'),
          CMS_LIVE_SKIP_CPP_TESTS: '1',
          CMS_WAVE1_DB_TEST_BIN: '/nonexistent-skip-in-falsify',
        }),
        /connect refused: cms_auth_app -> cms_bank/
      )
    );

    const d4Dir = stageTree('defect4-drifted-header');
    tempDirs.push(d4Dir);
    const d4Header = join(d4Dir, 'db', 'include', 'cms', 'db', 'services', 'auth_tables.hpp');
    if (!existsSync(d4Header)) {
      throw new Error(`missing header in staged tree: ${d4Header}`);
    }
    writeFileSync(d4Header, `${readFileSync(d4Header, 'utf8')}\n// intentional drift\n`, 'utf8');
    results.push(
      checkResult(
        'defect 4: drifted auth_tables.hpp caught by sync.ts --check',
        false,
        runCmd('bun', ['run', join(repoRoot, 'tools/schema-sync/sync.ts'), '--root', d4Dir, '--check']),
        /drifted: db\/include\/cms\/db\/services\/auth_tables\.hpp/
      )
    );
  } finally {
    for (const dir of tempDirs) {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  let failed = 0;
  for (const res of results) {
    if (res.passed) {
      console.log(`  [ok] ${res.name} (${res.detail})`);
    } else {
      failed += 1;
      console.error(`  [!!] ${res.name} — ${res.detail}`);
    }
  }
  console.log(`falsify-6db summary: ${results.length - failed} passed, ${failed} failed`);
  process.exit(failed === 0 ? 0 : 1);
}

main();
