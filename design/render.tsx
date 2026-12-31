import { renderToStaticMarkup } from "react-dom/server";
import { settingsFixture } from "./catalogue.ts";
import { taskFormFixture } from "./pages/admin_task_form.tsx";
import { adminFixture, generateFixture, homeFixture, landingFixture, modelsFixture, signinFixture, signupFixture, signupRetentionFixture, taskFixture, taskFixtureForSlug, taskListFixture } from "./fixtures.ts";
import { progressFixture } from "./pages/progress.tsx";
import { AdminHome } from "./pages/admin_home.tsx";
import { AdminApproveTask, approveTaskFixture } from "./pages/admin_approve_task.tsx";
import { AuthOidc, authOidcFixture } from "./pages/auth_oidc.tsx";
import { AuthPasskey, authPasskeyFixture } from "./pages/auth_passkey.tsx";
import { AuthStepUp, authStepUpFixture } from "./pages/auth_step_up.tsx";
import { AuthTotp, authTotpFixture } from "./pages/auth_totp.tsx";
import { AdminCloseAccount, closeAccountFixture } from "./pages/admin_close_account.tsx";
import { AdminComparisons, comparisonsFixture } from "./pages/admin_comparisons.tsx";
import { AdminGenerate } from "./pages/admin_generate.tsx";
import { AdminModels } from "./pages/admin_models.tsx";
import { AdminOrgs, orgsFixture } from "./pages/admin_orgs.tsx";
import { AdminPublish, publishFixture } from "./pages/admin_publish.tsx";
import { AdminTaskForm } from "./pages/admin_task_form.tsx";
import { ClassroomAssignments, classroomAssignmentsFixture } from "./pages/classroom_assignments.tsx";
import { ClassroomIndex, classroomIndexFixture } from "./pages/classroom_index.tsx";
import { ClassroomStream, classroomStreamFixture } from "./pages/classroom_stream.tsx";
import { Home } from "./pages/home.tsx";
import { Curriculum } from "./pages/curriculum.tsx";
import { ErrorPage, errorPageFixture } from "./pages/error_page.tsx";
import { Level, levelFixture } from "./pages/level.tsx";
import { Maintenance, maintenanceFixture } from "./pages/maintenance.tsx";
import { Policy, policyFixture } from "./pages/policy.tsx";
import { Progress } from "./pages/progress.tsx";
import { Settings } from "./pages/settings.tsx";
import { Signin } from "./pages/signin.tsx";
import { Signup } from "./pages/signup.tsx";
import { SubmissionStatus, submissionStatusFixture } from "./pages/submission_status.tsx";
import { Task } from "./pages/task.tsx";
import { Tasks } from "./pages/tasks.tsx";
import { Verify, verifyFixture } from "./pages/verify.tsx";
import type { Mode } from "./slots.ts";
import type { Locale } from "./locale.tsx";

// The registry is the single list of pages. The gate compares it against the templates on disk, so a page
// without a generated template — or a template with no page — is a failure rather than a silent omission.
// A page component is a function of the render locale as well as the mode: the template port renders the
// Thai set, the served default, and the preview asks the locale context for the one its request carries.
export type PageComponent = (mode: Mode, locale: Locale) => React.ReactElement;

const dataOf = (locale: Locale) => ({
  admin: adminFixture[locale],
  approveTask: approveTaskFixture[locale],
  authOidc: authOidcFixture[locale],
  authPasskey: authPasskeyFixture[locale],
  authStepUp: authStepUpFixture[locale],
  authTotp: authTotpFixture[locale],
  classroomAssignments: classroomAssignmentsFixture[locale],
  classroomIndex: classroomIndexFixture[locale],
  classroomStream: classroomStreamFixture[locale],
  closeAccount: closeAccountFixture[locale],
  comparisons: comparisonsFixture[locale],
  errorPage: errorPageFixture[locale],
  generate: generateFixture[locale],
  models: modelsFixture[locale],
  publish: publishFixture[locale],
  taskForm: taskFormFixture[locale],
  home: homeFixture[locale],
  landing: landingFixture[locale],
  level: levelFixture[locale],
  maintenance: maintenanceFixture[locale],
  orgs: orgsFixture[locale],
  policy: policyFixture[locale],
  progress: progressFixture[locale],
  settings: settingsFixture[locale],
  signin: signinFixture[locale],
  signup: signupFixture[locale],
  submissionStatus: submissionStatusFixture[locale],
  task: taskFixture[locale],
  tasks: taskListFixture[locale],
  verify: verifyFixture[locale],
});

export const renderPage = (name: string, mode: Mode, locale: Locale, taskSlug?: string): React.ReactElement => {
  const data = dataOf(locale);
  switch (name) {
    case "admin_home":
      return <AdminHome mode={mode} data={data.admin} />;
    case "admin_approve_task":
      return <AdminApproveTask mode={mode} data={data.approveTask} />;
    case "auth_oidc":
      return <AuthOidc mode={mode} data={data.authOidc} />;
    case "auth_passkey":
      return <AuthPasskey mode={mode} data={data.authPasskey} />;
    case "auth_step_up":
      return <AuthStepUp mode={mode} data={data.authStepUp} />;
    case "auth_totp":
      return <AuthTotp mode={mode} data={data.authTotp} />;
    case "classroom_assignments":
      return <ClassroomAssignments mode={mode} data={data.classroomAssignments} />;
    case "classroom_index":
      return <ClassroomIndex mode={mode} data={data.classroomIndex} />;
    case "classroom_stream":
      return <ClassroomStream mode={mode} data={data.classroomStream} />;
    case "admin_close_account":
      return <AdminCloseAccount mode={mode} data={data.closeAccount} />;
    case "admin_comparisons":
      return <AdminComparisons mode={mode} data={data.comparisons} />;
    case "admin_generate":
      return <AdminGenerate mode={mode} data={data.generate} />;
    case "admin_models":
      return <AdminModels mode={mode} data={data.models} />;
    case "admin_orgs":
      return <AdminOrgs mode={mode} data={data.orgs} />;
    case "admin_publish":
      return <AdminPublish mode={mode} data={data.publish} />;
    case "admin_task_form":
      return <AdminTaskForm mode={mode} data={data.taskForm} />;
    case "home":
      return <Home mode={mode} data={data.landing} />;
    case "maintenance":
      return <Maintenance mode={mode} data={data.maintenance} />;
    case "curriculum":
      return <Curriculum mode={mode} data={data.home} />;
    case "error_page":
      return <ErrorPage mode={mode} data={data.errorPage} />;
    case "level":
      return <Level mode={mode} data={data.level} />;
    case "policy":
      return <Policy mode={mode} data={data.policy} />;
    case "progress":
      return <Progress mode={mode} data={data.progress} />;
    case "settings":
      return <Settings mode={mode} data={data.settings} />;
    case "signin":
      return <Signin mode={mode} data={data.signin} />;
    case "signup":
      return (
        <Signup
          mode={mode}
          data={data.signup}
          organisations={[{ id: "a0000001-1111-4111-8111-0000000000aa", name: "MWIT" }]}
          retention={signupRetentionFixture[locale]}
        />
      );
    case "submission_status":
      return <SubmissionStatus mode={mode} data={data.submissionStatus} />;
    case "task":
      return <Task mode={mode} data={taskFixtureForSlug(taskSlug, locale)} />;
    case "tasks":
      return <Tasks mode={mode} data={data.tasks} />;
    case "verify":
      return <Verify mode={mode} data={data.verify} />;
    default:
      throw new Error(`no such page: ${name}`);
  }
};

export const pages: Record<string, PageComponent> = {
  admin_home: (mode, locale) => renderPage("admin_home", mode, locale),
  admin_approve_task: (mode, locale) => renderPage("admin_approve_task", mode, locale),
  auth_oidc: (mode, locale) => renderPage("auth_oidc", mode, locale),
  auth_passkey: (mode, locale) => renderPage("auth_passkey", mode, locale),
  auth_step_up: (mode, locale) => renderPage("auth_step_up", mode, locale),
  auth_totp: (mode, locale) => renderPage("auth_totp", mode, locale),
  classroom_assignments: (mode, locale) => renderPage("classroom_assignments", mode, locale),
  classroom_index: (mode, locale) => renderPage("classroom_index", mode, locale),
  classroom_stream: (mode, locale) => renderPage("classroom_stream", mode, locale),
  admin_close_account: (mode, locale) => renderPage("admin_close_account", mode, locale),
  admin_comparisons: (mode, locale) => renderPage("admin_comparisons", mode, locale),
  admin_generate: (mode, locale) => renderPage("admin_generate", mode, locale),
  admin_models: (mode, locale) => renderPage("admin_models", mode, locale),
  admin_orgs: (mode, locale) => renderPage("admin_orgs", mode, locale),
  admin_publish: (mode, locale) => renderPage("admin_publish", mode, locale),
  admin_task_form: (mode, locale) => renderPage("admin_task_form", mode, locale),
  home: (mode, locale) => renderPage("home", mode, locale),
  maintenance: (mode, locale) => renderPage("maintenance", mode, locale),
  curriculum: (mode, locale) => renderPage("curriculum", mode, locale),
  error_page: (mode, locale) => renderPage("error_page", mode, locale),
  level: (mode, locale) => renderPage("level", mode, locale),
  policy: (mode, locale) => renderPage("policy", mode, locale),
  progress: (mode, locale) => renderPage("progress", mode, locale),
  settings: (mode, locale) => renderPage("settings", mode, locale),
  signin: (mode, locale) => renderPage("signin", mode, locale),
  signup: (mode, locale) => renderPage("signup", mode, locale),
  submission_status: (mode, locale) => renderPage("submission_status", mode, locale),
  task: (mode, locale) => renderPage("task", mode, locale),
  tasks: (mode, locale) => renderPage("tasks", mode, locale),
  verify: (mode, locale) => renderPage("verify", mode, locale),
};

export const render = (name: string, mode: Mode): string => {
  // The port has no request in hand, so it renders the served default: Thai.
  return `<!doctype html>\n${renderToStaticMarkup(renderPage(name, mode, "th"))}\n`;
};
