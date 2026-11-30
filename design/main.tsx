/// <reference types="vite/client" />
import { createContext, useContext } from "react";
import { createRoot } from "react-dom/client";
import { createBrowserRouter, Link, RouterProvider, useSearchParams } from "react-router";
import { pages, type PageComponent } from "./render.tsx";
import { LanguagePicker, LOCALE_LABEL, type Locale } from "./components/LanguagePicker.tsx";

import "../web/app.css";

const LOCALE_CONTEXT = createContext<Locale>("en");

const isLocale = (value: string | null): value is Locale => value === "en" || value === "th";

function useLocale(): Locale {
  const [params] = useSearchParams();
  const raw = params.get("lang");
  const fallback = useContext(LOCALE_CONTEXT);
  return isLocale(raw) ? raw : fallback;
}

function LocaleProvider({ children }: { children: React.ReactNode }) {
  const [params] = useSearchParams();
  const raw = params.get("lang");
  const locale: Locale = isLocale(raw) ? raw : "en";
  return <LOCALE_CONTEXT.Provider value={locale}>{children}</LOCALE_CONTEXT.Provider>;
}

function Index() {
  return (
    <ul>
      {Object.keys(pages).map((name) => (
        <li key={name}>
          <Link to={`/${name}`}>{name}</Link>
        </li>
      ))}
    </ul>
  );
}

function LanguageSwitch() {
  const locale = useLocale();
  return (
    <details className="dropdown dropdown-end">
      <summary className="btn btn-ghost btn-sm gap-2">{LOCALE_LABEL[locale]}</summary>
      <ul className="dropdown-content menu z-10 mt-2 w-36 rounded-box bg-base-200 p-2 text-sm">
        {(Object.keys(LOCALE_LABEL) as Locale[]).map((option) => (
          <li key={option}>
            <Link to={"?lang=" + option} hrefLang={option} aria-current={option === locale ? "true" : undefined}>
              {LOCALE_LABEL[option]}
            </Link>
          </li>
        ))}
      </ul>
    </details>
  );
}

const routes = [
  { path: "/", element: <Index /> },
  ...Object.entries(pages).map(([name, Page]: [string, PageComponent]) => ({
    path: `/${name}`,
    element: Page("design"),
  })),
];

const router = createBrowserRouter(routes);

createRoot(document).render(
  <LocaleProvider>
    <RouterProvider router={router} />
  </LocaleProvider>,
);
