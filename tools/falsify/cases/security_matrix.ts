import type { FalsifyCase, Gate } from "../contract.ts";

const red = (message: string): FalsifyCase["expect"] => ({ status: "non-zero", message, messageMatch: "case-insensitive" });

/// The five-language nsjail + Kafel security matrix: the static contract is falsified by plants in the
/// matrix definition, the probes and the Kafel policies. The live execution half is host-blocked on a
/// runner without nsjail and reports that as blocked (exit 77), never as passed.
export const SECURITY_MATRIX_GATE: Gate = {
  id: "security-matrix",
  stage: ["deploy", "tools"],
  command: { command: "bash", args: ["tools/bench/security-matrix/run.sh", "--static-only"] },
  cases: [
    {
      name: "control",
      expect: { status: "zero" },
    },
    {
      name: "policy-file-missing",
      plant: [{ kind: "remove", path: "deploy/nsjail/kafel/c17.run.kafel" }],
      expect: red("names kafel policy c17.run.kafel, which deploy/nsjail/kafel does not contain"),
    },
    {
      name: "network-syscall-allowed",
      plant: [
        {
          kind: "patch",
          path: "deploy/nsjail/kafel/cpp.run.kafel",
          find: "read, write, openat, close, newfstat, newfstatat, lseek, pread64, access,",
          replace: "read, write, openat, close, newfstat, newfstatat, lseek, pread64, access, socket,",
        },
      ],
      expect: red("allows forbidden syscall socket"),
    },
    {
      name: "escape-syscall-allowed",
      plant: [
        {
          kind: "patch",
          path: "deploy/nsjail/kafel/python3.run.kafel",
          find: "execve, clone, clone3, futex",
          replace: "execve, ptrace, clone, clone3, futex",
        },
      ],
      expect: red("allows forbidden syscall ptrace"),
    },
    {
      name: "sigsys-target-allowed",
      plant: [
        {
          kind: "patch",
          path: "deploy/nsjail/kafel/rust.run.kafel",
          find: "read, write, openat, close, newfstat, newfstatat, lseek, pread64, access,",
          replace: "read, write, openat, close, newfstat, newfstatat, lseek, pread64, access, symlink,",
        },
      ],
      expect: red("allows forbidden syscall symlink"),
    },
    {
      name: "ipc-syscall-outside-runtime",
      plant: [{ kind: "patch", path: "deploy/nsjail/kafel/c17.run.kafel", find: "readlinkat,", replace: "readlinkat, socketpair," }],
      expect: red("allows forbidden syscall socketpair"),
    },
    {
      name: "undefined-kafel-syscall",
      plant: [{ kind: "patch", path: "deploy/nsjail/kafel/c17.run.kafel", find: "readlinkat,", replace: "readlinkat, fstat," }],
      expect: red("names syscall fstat, which the bundled Kafel table does not define"),
    },
    {
      name: "policy-not-default-deny",
      plant: [{ kind: "patch", path: "deploy/nsjail/kafel/c17.run.kafel", find: "USE c17_run\nDEFAULT KILL\n", replace: "USE c17_run\n" }],
      expect: red("is not a default-deny POLICY"),
    },
    {
      name: "old-invalid-default-syntax",
      plant: [{ kind: "patch", path: "deploy/nsjail/kafel/c17.run.kafel", find: "USE c17_run\nDEFAULT KILL\n", replace: "USE c17_run DEFAULT\n" }],
      expect: red("DEFAULT needs a deny action"),
    },
    {
      name: "default-action-allows",
      plant: [{ kind: "patch", path: "deploy/nsjail/kafel/c17.run.kafel", find: "DEFAULT KILL\n", replace: "DEFAULT ALLOW\n" }],
      expect: red("DEFAULT ALLOW is not a deny action"),
    },
    {
      name: "family-removed-from-matrix",
      plant: [{ kind: "patch", path: "tools/bench/security-matrix/matrix.json", find: '"id": "c17",', replace: '"id": "c99",' }],
      expect: red('matrix.json has no family "c17"'),
    },
    {
      name: "probe-loses-an-attack-mode",
      plant: [
        {
          kind: "patch",
          path: "tools/bench/security-matrix/probes/attack.py",
          find: '    "sigsys": mode_sigsys,',
          replace: '    "other": mode_sigsys,',
        },
      ],
      expect: red('probe probes/attack.py does not handle mode "sigsys"'),
    },
    {
      name: "network-isolation-disabled",
      plant: [{ kind: "patch", path: "tools/bench/security-matrix/matrix.json", find: '"clone_newnet": true', replace: '"clone_newnet": false' }],
      expect: red("matrix limits must keep clone_newnet true"),
    },
    {
      name: "process-limit-above-rlimit",
      plant: [{ kind: "patch", path: "tools/bench/security-matrix/matrix.json", find: '"run_process_limit": 32', replace: '"run_process_limit": 128' }],
      expect: red("matrix run_process_limit must be positive and no larger than rlimit_nproc"),
    },
    {
      name: "attack-removed-from-matrix",
      plant: [{ kind: "patch", path: "tools/bench/security-matrix/matrix.json", find: '"id": "tle",', replace: '"id": "long-running",' }],
      expect: red('matrix.json has no attack "tle"'),
    },
  ],
};
