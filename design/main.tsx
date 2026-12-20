/// <reference types="vite/client" />
import { useEffect } from "react";
import { createRoot } from "react-dom/client";
import { createBrowserRouter, RouterProvider, useSearchParams } from "react-router";
import { pages, type PageComponent } from "./render.tsx";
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

const routes = [
  { path: "/", element: <PreviewRoute name="home" /> },
  { path: "/_index", element: <Index /> },
  ...Object.entries(pages).map(([name, Page]: [string, PageComponent]) => ({
    path: `/${name}`,
    element: (
      <LocaleProvider>
        <PreviewScripts />
        <LocalePage name={name} Page={Page} />
      </LocaleProvider>
    ),
  })),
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

function LocalePage({ name, Page }: { name: string; Page: PageComponent }) {
  const locale = useLocale();
  return Page("design", locale);
}

const router = createBrowserRouter(routes);

createRoot(document).render(<RouterProvider router={router} />);

