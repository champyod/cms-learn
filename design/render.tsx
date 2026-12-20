import { renderToStaticMarkup } from "react-dom/server";
import { settingsFixture } from "./catalogue.ts";
import { adminFixture, homeFixture, modelsFixture, signinFixture, signupFixture, taskFixture, taskListFixture } from "./fixtures.ts";
import { AdminHome } from "./pages/admin_home.tsx";
import { AdminGenerate, generateFixture } from "./pages/admin_generate.tsx";
import { AdminModels } from "./pages/admin_models.tsx";
import { AdminOrgs, orgsFixture } from "./pages/admin_orgs.tsx";
import { AdminTaskForm, taskFormFixture } from "./pages/admin_task_form.tsx";
import { Home } from "./pages/home.tsx";
import { Maintenance, maintenanceFixture } from "./pages/maintenance.tsx";
import { Policy, policyFixture } from "./pages/policy.tsx";
import { Progress, progressFixture } from "./pages/progress.tsx";
import { Settings } from "./pages/settings.tsx";
import { Signin } from "./pages/signin.tsx";
import { Signup } from "./pages/signup.tsx";
import { Task } from "./pages/task.tsx";
import { Tasks } from "./pages/tasks.tsx";
import type { Mode } from "./slots.ts";

// The registry is the single list of pages. The gate compares it against the templates on disk, so a page
// without a generated template — or a template with no page — is a failure rather than a silent omission.
export const pages: Record<string, (mode: Mode) => React.ReactElement> = {
  admin_home: (mode) => <AdminHome mode={mode} data={adminFixture} />,
  admin_generate: (mode) => <AdminGenerate mode={mode} data={generateFixture} />,
  admin_models: (mode) => <AdminModels mode={mode} data={modelsFixture} />,
  admin_orgs: (mode) => <AdminOrgs mode={mode} data={orgsFixture} />,
  admin_task_form: (mode) => <AdminTaskForm mode={mode} data={taskFormFixture} />,
  home: (mode) => <Home mode={mode} data={homeFixture} />,
  maintenance: (mode) => <Maintenance mode={mode} data={maintenanceFixture} />,
  policy: (mode) => <Policy mode={mode} data={policyFixture} />,
  progress: (mode) => <Progress mode={mode} data={progressFixture} />,
  settings: (mode) => <Settings mode={mode} data={settingsFixture} />,
  signin: (mode) => <Signin mode={mode} data={signinFixture} />,
  signup: (mode) => (
    <Signup
      mode={mode}
      data={signupFixture}
      organisations={[
        { id: "a0000001-1111-4111-8111-0000000000aa", name: "MWIT" },
      ]}
      retention={{
        notice: "ข้อมูลของผู้เรียนจะถูกเก็บไว้ตราบเท่าที่บัญชียังอยู่ ลบเมื่อบัญชีถูกลบ และขอลบได้ทุกเมื่อ",
        href: "/policy",
        link_label: "นโยบายความเป็นส่วนตัว",
      }}
    />
  ),
  task: (mode) => <Task mode={mode} data={taskFixture} />,
  tasks: (mode) => <Tasks mode={mode} data={taskListFixture} />,
};

export const render = (name: string, mode: Mode): string => {
  const page = pages[name];
  if (page === undefined) {
    throw new Error(`no such page: ${name}`);
  }
  return `<!doctype html>\n${renderToStaticMarkup(page(mode))}\n`;
};
