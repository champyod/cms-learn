/// <reference types="vite/client" />
import { createRoot } from "react-dom/client";
import { createBrowserRouter, Link, RouterProvider } from "react-router";
import { pages, type PageComponent } from "./render.tsx";

import "../web/app.css";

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

const routes = [
  { path: "/", element: <Index /> },
  ...Object.entries(pages).map(([name, Page]: [string, PageComponent]) => ({
    path: `/${name}`,
    element: Page("design"),
  })),
];

const router = createBrowserRouter(routes);

createRoot(document).render(<RouterProvider router={router} />);
