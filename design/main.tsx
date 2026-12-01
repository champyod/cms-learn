/// <reference types="vite/client" />
import { useEffect } from "react";
import { createRoot } from "react-dom/client";
import { createBrowserRouter, RouterProvider, useSearchParams } from "react-router";
import { pages, type PageComponent } from "./render.tsx";
import { LocaleProvider } from "./locale.tsx";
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
  { path: "/", element: <Index /> },
  ...Object.entries(pages).map(([name, Page]: [string, PageComponent]) => ({
    path: `/${name}`,
    element: (
      <>
        <RecordTheme />
        {Page("design")}
      </>
    ),
  })),
];

const router = createBrowserRouter(routes);

createRoot(document).render(
  <LocaleProvider>
    <RouterProvider router={router} />
  </LocaleProvider>,
);

