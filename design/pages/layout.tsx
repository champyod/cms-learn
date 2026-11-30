import { slot, type Mode } from "../slots.ts";
import { TopBar } from "../components/TopBar.tsx";

// The shell every page shares: one stylesheet generated from web/tokens.css, the site name, the navigation
// and the language switch. It takes the body as children so a page owns only its own content.
export interface LayoutProps {
  mode: Mode;
  site_name: string;
  heading: string;
  body: React.ReactNode;
}

export function Layout({ mode, site_name, heading, body }: LayoutProps) {
  return (
    <html lang={slot(mode, "locale", "th")} data-theme="cms">
      <head>
        <meta charSet="utf-8" />
        <meta name="viewport" content="width=device-width, initial-scale=1" />
        <title>{site_name}</title>
        <link rel="stylesheet" href="/static/app.css" />
        <link rel="icon" href="/static/favicon.svg" type="image/svg+xml" />
        {/* Pinned: htmx 4.0.0, vendored under web/public so production fetches nothing at runtime. The
            page works without it; what it adds is partial refresh, not the submission itself. */}
        {mode === "template" && <script src="/static/htmx.min.js" defer />}
      </head>
      <body className="min-h-dvh bg-base-100 text-base-content">
        <TopBar mode={mode} site_name={site_name} />
        <main className="mx-auto max-w-5xl px-4 py-8">{body}</main>
        <footer className="mx-auto max-w-5xl px-4 py-8 text-sm opacity-70">
          {slot(mode, "footer.notice", "เนื้อหาภาษาไทยและอังกฤษอยู่ในหน้าเดียวกัน")}
        </footer>
      </body>
    </html>
  );
}
