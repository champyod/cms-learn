import { slot, type Mode } from "../slots.ts";
import { TopBar } from "../components/TopBar.tsx";
import { useLocale, pick } from "../locale.tsx";
import { uiStrings } from "../strings.ts";

// The shell every page shares: one stylesheet generated from web/tokens.css, the site name, the navigation
// and the language switch. It takes the body as children so a page owns only its own content.
//
// The shell's own words come from the same data supply as a page's: the locale context in the preview,
// the server's fill in the shipped page. The template carries the slot; the preview picks the string.
export interface LayoutProps {
  mode: Mode;
  site_name: string;
  heading: string;
  body: React.ReactNode;
}

export function Layout({ mode, site_name, heading, body }: LayoutProps) {
  const locale = useLocale();
  const ui = uiStrings(locale);
  return (
    <html lang={slot(mode, "locale", locale)} data-theme="cms">
      <head>
        <meta charSet="utf-8" />
        <meta name="viewport" content="width=device-width, initial-scale=1" />
        <title>{slot(mode, "site_name", site_name)}</title>
        <link rel="stylesheet" href="/static/app.css" />
        <link rel="icon" href="/static/favicon.svg" type="image/svg+xml" />
        {/* Pinned: htmx 4.0.0, vendored under web/public so production fetches nothing at runtime. The
            page works without it; what it adds is partial refresh, not the submission itself. */}
        {mode === "template" && <script src="/static/htmx.min.js" defer />}
        {/* The face toggle is on every page; the watercolor engine is the landing's. Both scripts are
            progressive: without them the pages render, read and post exactly the same. */}
        {mode === "template" && <script src="/static/theme.js" defer />}
        {mode === "template" && <script src="/static/fluid-box.js" defer />}
        {mode === "template" && <script src="/static/landing.js" defer />}
      </head>
      <body className="min-h-dvh bg-bg text-ink">
        <TopBar mode={mode} site_name={site_name} />
        <main className="landing-main">{body}</main>
      </body>
    </html>
  );
}

export { pick };
