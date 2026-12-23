import { slot, type Mode } from "../slots.ts";
import { useLocale, type Locale } from "../locale.tsx";

// The 503 page. It carries no navigation and no script: every public route answers 503 while the site is
// under maintenance, so a link here would lead to another copy of this page and a call to action would fail.
export interface MaintenanceFixture {
  site_name: string;
  heading: string;
  message: string;
}

export const maintenanceFixture: Record<Locale, MaintenanceFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ปิดปรับปรุงชั่วคราว",
    message: "ขออภัย ระบบกำลังปรับปรุง จะกลับมาให้บริการโดยเร็วที่สุด",
  },
  en: {
    site_name: "CMS Learn",
    heading: "Under maintenance",
    message: "The site is being upgraded and will be back shortly.",
  },
};

export function Maintenance({ mode, data }: { mode: Mode; data: MaintenanceFixture }) {
  const locale = useLocale();
  return (
    <html lang={slot(mode, "locale", locale)} data-theme="cms">
      <head>
        <meta charSet="utf-8" />
        <meta name="viewport" content="width=device-width, initial-scale=1" />
        <title>{slot(mode, "site_name", data.site_name)}</title>
        <link rel="stylesheet" href="/static/app.css" />
        <link rel="icon" href="/static/favicon.svg" type="image/svg+xml" />
      </head>
      <body className="min-h-dvh bg-base-100 text-base-content">
        <main className="mx-auto max-w-2xl px-4 py-16">
          <h1 className="text-2xl font-semibold tracking-tight">
            {slot(mode, "heading", data.heading)}
          </h1>
          <p className="mt-4">{slot(mode, "message", data.message)}</p>
        </main>
      </body>
    </html>
  );
}
