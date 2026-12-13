/// <reference types="vite/client" />
import { useEffect } from "react";
import { createRoot } from "react-dom/client";
import { createBrowserRouter, RouterProvider, useSearchParams } from "react-router";
import { pages, type PageComponent } from "./render.tsx";
import { LocaleProvider, useLocale } from "./locale.tsx";
import { applyRecord } from "./record.ts";

import "../web/app.css";

function RecordTheme() {
  const [params] = useSearchParams();
  useEffect(() => {
    applyRecord(document.documentElement, params.get("theme"));
  }, [params]);
  return null;
}

function Index() {
  return (
    <ul>
      {Object.keys(pages).map((name) => (
        <li key={name}>{name}</li>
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
        <RecordTheme />
        <LocalePage name={name} Page={Page} />
      </LocaleProvider>
    ),
  })),
];

function PreviewRoute({ name }: { name: string }) {
  const Page = pages[name];
  return (
    <LocaleProvider>
      <RecordTheme />
      <LocalePage name={name} Page={Page} />
    </LocaleProvider>
  );
}

// The registry hands the page the locale the provider holds, so a ?lang= switch rebuilds the page
// from the fixture of that locale — i18n through the data supply, not a translation pass over markup.
function LocalePage({ name, Page }: { name: string; Page: PageComponent }) {
  const locale = useLocale();
  return Page("design", locale);
}

const router = createBrowserRouter(routes);

createRoot(document).render(<RouterProvider router={router} />);

