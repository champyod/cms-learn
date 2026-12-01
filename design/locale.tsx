import { createContext, useContext } from "react";

export type Locale = "th" | "en";

const LOCALE_CONTEXT = createContext<Locale | null>(null);

const isLocale = (value: string | null): value is Locale => value === "en" || value === "th";

// Outside a router (the port renders the tree standalone) the context holds null and the default
// is Thai, the served default. Inside one, the provider holds the ?lang= value, default English.
export function useLocale(): Locale {
  return useContext(LOCALE_CONTEXT) ?? "th";
}

export function LocaleProvider({ children }: { children: React.ReactNode }) {
  const raw = new URLSearchParams(window.location.search).get("lang");
  const locale: Locale = isLocale(raw) ? raw : "en";
  return <LOCALE_CONTEXT.Provider value={locale}>{children}</LOCALE_CONTEXT.Provider>;
}
