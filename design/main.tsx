/// <reference types="vite/client" />
import { useEffect } from "react";
import { createRoot } from "react-dom/client";
import { createBrowserRouter, RouterProvider, useLocation, useSearchParams } from "react-router";
import { pages, renderPage, type PageComponent } from "./render.tsx";
import { LocaleProvider, useLocale } from "./locale.tsx";

import "../web/app.css";

const themeScript = new URL("../web/public/theme.js", import.meta.url).href;
const fluidScript = new URL("../web/public/fluid-box.js", import.meta.url).href;
const landingScript = new URL("../web/public/landing.js", import.meta.url).href;

// The two scripts are written once the router has rendered, because both are IIFEs that query the DOM
// at eval time: loading them as imports would find an empty document and bind nothing. The module
// markers keep a route change from loading the same script twice.
function PreviewScripts() {
  useEffect(() => {
    document.querySelectorAll("script[data-preview-script]").forEach((node) => node.remove());

    const theme = document.createElement("script");
    theme.type = "module";
    theme.src = themeScript;
    theme.setAttribute("data-preview-script", "theme");

    const fluid = document.createElement("script");
    fluid.type = "module";
    fluid.src = fluidScript;
    fluid.setAttribute("data-preview-script", "fluid");

    const landing = document.createElement("script");
    landing.type = "module";
    landing.src = landingScript;
    landing.setAttribute("data-preview-script", "landing");

    fluid.addEventListener("load", () => document.body.append(landing));
    fluid.addEventListener("error", () => document.body.append(landing));

    document.body.append(theme, fluid);
  }, []);
  return null;
}

function Index() {
  return (
    <ul>
      {Object.keys(pages).map((name) => (
        <li key={name}>
          <a href={`/${name}`}>{name}</a>
        </li>
      ))}
    </ul>
  );
}

// Resolves a pathname to a page in `pages` dynamically:
// /admin -> admin_home
// /admin/tasks/new -> admin_task_form
// /admin/approve-task -> admin_approve_task
// /tasks/range-sum-query -> task
// /tasks -> tasks
function resolvePageName(pathname: string): string {
  const clean = pathname.replace(/^\/+|\/+$/g, "");
  if (!clean) return "home";

  const direct = clean.replace(/[-\/]/g, "_");
  if (direct in pages) return direct;

  if (clean === "admin") return "admin_home";
  if (clean === "admin/tasks/new") return "admin_task_form";
  if (clean === "auth" || clean === "auth/sign-in") return "signin";
  if (clean === "auth/passkey") return "auth_passkey";
  if (clean === "auth/totp") return "auth_totp";
  if (clean === "auth/oidc") return "auth_oidc";
  if (clean === "auth/step-up") return "auth_step_up";
  if (clean === "classrooms") return "classroom_index";
  if (/^classrooms\/[^/]+\/stream$/.test(clean)) return "classroom_stream";
  if (/^classrooms\/[^/]+\/assignments$/.test(clean)) return "classroom_assignments";
  if (/^classrooms\/[^/]+\/people$/.test(clean)) return "classroom_people";
  if (/^classrooms\/[^/]+\/grades$/.test(clean)) return "classroom_grades";
  if (/^classrooms\/[^/]+\/similarity$/.test(clean)) return "classroom_similarity";
  if (clean.startsWith("submissions/")) return "submission_status";
  if (clean.startsWith("tasks/")) return "task";
  if (clean === "error") return "error_page";

  const snake = clean.replace(/-/g, "_").replace(/\//g, "_");
  if (snake in pages) return snake;

  const firstSeg = clean.split("/")[0];
  if (firstSeg in pages) return firstSeg;

  return "home";
}

function DynamicPage() {
  const [params] = useSearchParams();
  const location = useLocation();
  const pageName = resolvePageName(location.pathname);
  const clean = location.pathname.replace(/^\/+|\/+$/g, "");
  const taskSlug = clean.startsWith("tasks/") ? clean.slice("tasks/".length).split("/")[0] : undefined;
  const Page = pages[pageName] ?? pages.home;
  void params;
  return (
    <LocaleProvider>
      <PreviewScripts />
      <LocalePage name={pageName} taskSlug={taskSlug} Page={Page} />
    </LocaleProvider>
  );
}

const routes = [
  { path: "/_index", element: <Index /> },
  { path: "*", element: <DynamicPage /> },
];

function PreviewRoute({ name }: { name: string }) {
  const Page = pages[name];
  return (
    <LocaleProvider>
      <PreviewScripts />
      <LocalePage name={name} Page={Page} />
    </LocaleProvider>
  );
}

function LocalePage({ name, taskSlug, Page }: { name: string; taskSlug?: string; Page: PageComponent }) {
  const locale = useLocale();
  if (name === "task") {
    return renderPage("task", "design", locale, taskSlug);
  }
  return Page("design", locale);
}

const router = createBrowserRouter(routes);

createRoot(document).render(<RouterProvider router={router} />);

