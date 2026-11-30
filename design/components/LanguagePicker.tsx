import { loopEnd, loopStart, slot, when, otherwise, endWhen, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";

export type Locale = "th" | "en";

export const LOCALE_LABEL: Record<Locale, string> = { th: "ไทย", en: "English" };

export interface LanguagePickerProps {
  mode: Mode;
}

interface LocaleOption {
  code: Locale;
  label: string;
}

const LOCALES: LocaleOption[] = [
  { code: "en", label: LOCALE_LABEL.en },
  { code: "th", label: LOCALE_LABEL.th },
];

const placeholderLocale: LocaleOption = { code: "en", label: "" };

export function LanguagePicker({ mode }: LanguagePickerProps) {
  return (
    <details className="dropdown dropdown-end">
      <summary className="btn btn-ghost btn-sm gap-2">
        {when(mode, "has_current_locale")}
        {slot(mode, "current_locale_label", LOCALE_LABEL.en)}
        {endWhen(mode)}
        {when(mode, "not has_current_locale")}
        {slot(mode, "other_locale_label", LOCALE_LABEL.en)}
        {endWhen(mode)}
      </summary>      <RepeatList
        mode={mode}
        tag="ul"
        className="dropdown-content menu z-10 mt-2 w-36 rounded-box bg-base-200 p-2 text-sm"
        alias="locale"
        collection="locales"
        items={LOCALES}
        placeholder={placeholderLocale}
      >
        {(option) => (
          <li>
            <a
              href={"?lang=" + slot(mode, "locale.code", option.code)}
              hrefLang={slot(mode, "locale.code", option.code)}
            >
              {slot(mode, "locale.label", option.label)}
            </a>
            {when(mode, "locale.is_current")}
            <span className="sr-only">current</span>
            {endWhen(mode)}
          </li>
        )}
      </RepeatList>
    </details>
  );
}
