// The locale is the root of the tree, so this is the root layout: `<html lang>` is the language the
// text is actually in, which is what decides Thai line-breaking and font fallback. A layout above the
// locale could not know it.
import type { ReactNode } from "react";
import { notFound } from "next/navigation";
import "../../../tokens.css";
import "../../styles/app.css";
import { LOCALES, isLocale } from "@/lib/bank";

export const generateStaticParams = (): { locale: string }[] => LOCALES.map((locale) => ({ locale }));

const LocaleLayout = async ({
  children,
  params,
}: {
  children: ReactNode;
  params: Promise<{ locale: string }>;
}) => {
  const { locale } = await params;
  if (!isLocale(locale)) notFound();
  return (
    <html lang={locale}>
      <body>
        <div className="wrap">{children}</div>
      </body>
    </html>
  );
};

export default LocaleLayout;
