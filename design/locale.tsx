import { createContext, useContext } from "react";
import { useSearchParams } from "react-router";

export type Locale = "th" | "en";

export const LOCALE_LABEL: Record<Locale, string> = { th: "ไทย", en: "English" };

interface LocaleState {
  locale: Locale;
  setLocale: (next: Locale) => void;
}

const LOCALE_CONTEXT = createContext<LocaleState | null>(null);

const isLocale = (value: string | null): value is Locale => value === "en" || value === "th";

// Outside a router (the port renders the tree standalone) the context holds null and useLocale
// falls back to Thai, the served default. Inside one, the provider holds the ?lang= value, and the
// absence of the parameter is English inside the preview — the preview's own default, named by the
// picker's label — while the shipped page keeps Thai as its served default.
export function useLocale(): Locale {
  return useContext(LOCALE_CONTEXT)?.locale ?? "th";
}

export function useSetLocale(): ((next: Locale) => void) | null {
  return useContext(LOCALE_CONTEXT)?.setLocale ?? null;
}

// The rule the bilingual track fields already follow: the English side wins only when the request
// names English and the value exists; everything else falls back to Thai, the served default.
export const pick = (locale: Locale, en: string, th: string): string =>
  locale === "en" && en ? en : th;

export function LocaleProvider({ children }: { children: React.ReactNode }) {
  const [params, setParams] = useSearchParams();
  const raw = params.get("lang");
  const locale: Locale = isLocale(raw) ? raw : "en";
  const setLocale = (next: Locale) => {
    const nextParams = new URLSearchParams(params);
    if (next === "en") {
      nextParams.set("lang", "en");
    } else {
      nextParams.set("lang", next);
    }
    setParams(nextParams);
  };
  return <LOCALE_CONTEXT.Provider value={{ locale, setLocale }}>{children}</LOCALE_CONTEXT.Provider>;
}
