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
// falls back to Thai, the served default. Inside one, the provider holds the ?lang= value,
// default English, and setLocale rewrites that parameter without a reload.
export function useLocale(): Locale {
  return useContext(LOCALE_CONTEXT)?.locale ?? "th";
}

export function useSetLocale(): ((next: Locale) => void) | null {
  return useContext(LOCALE_CONTEXT)?.setLocale ?? null;
}

export function LocaleProvider({ children }: { children: React.ReactNode }) {
  const [params, setParams] = useSearchParams();
  const raw = params.get("lang");
  const locale: Locale = isLocale(raw) ? raw : "en";
  const setLocale = (next: Locale) => {
    const nextParams = new URLSearchParams(params);
    if (next === "en") {
      nextParams.delete("lang");
    } else {
      nextParams.set("lang", next);
    }
    setParams(nextParams);
  };
  return <LOCALE_CONTEXT.Provider value={{ locale, setLocale }}>{children}</LOCALE_CONTEXT.Provider>;
}
