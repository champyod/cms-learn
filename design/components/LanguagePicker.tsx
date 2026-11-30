import { slot, type Mode } from "../slots.ts";

export type Locale = "th" | "en";

export const LOCALE_LABEL: Record<Locale, string> = { th: "ไทย", en: "English" };

export interface LanguagePickerProps {
  mode: Mode;
}

export function LanguagePicker({ mode }: LanguagePickerProps) {
  return (
    <a
      className="btn btn-ghost btn-sm"
      href={"?" + "lang=" + slot(mode, "other_locale", "en")}
      hrefLang={slot(mode, "other_locale", "en")}
    >
      {slot(mode, "other_locale_label", LOCALE_LABEL.en)}
    </a>
  );
}
