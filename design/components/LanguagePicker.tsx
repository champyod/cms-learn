import { useLocale, useSetLocale, LOCALE_LABEL, type Locale } from "../locale.tsx";
import { endWhen, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";

export interface LanguagePickerProps {
  mode: Mode;
}

interface LocaleOption {
  code: Locale;
  label: string;
}

const LOCALES: LocaleOption[] = [
  { code: "en", label: "English" },
  { code: "th", label: "ไทย" },
];

const placeholderLocale: LocaleOption = { code: "en", label: "" };

export function LanguagePicker({ mode }: LanguagePickerProps) {
  const setLocale = useSetLocale();
  const locale = useLocale();
  const current: LocaleOption = { code: locale, label: LOCALE_LABEL[locale] };
  return (
    <details className="dropdown dropdown-end">
      <summary className="btn btn-ghost btn-sm gap-2">
        {mode === "template" ? (
          <>
            {when(mode, "has_current_locale")}
            {slot(mode, "current_locale_label", "English")}
            {endWhen(mode)}
            {when(mode, "not has_current_locale")}
            {slot(mode, "other_locale_label", "English")}
            {endWhen(mode)}
          </>
        ) : (
          slot(mode, "current_locale_label", current.label)
        )}
      </summary>
      <RepeatList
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
              onClick={(event) => {
                if (setLocale !== null) {
                  event.preventDefault();
                  setLocale(option.code);
                }
              }}
            >
              {slot(mode, "locale.label", option.label)}
            </a>
            {mode === "template" ? (
              <>
                {when(mode, "locale.is_current")}
                <span className="sr-only">current</span>
                {endWhen(mode)}
              </>
            ) : (
              option.code === locale && <span className="sr-only">current</span>
            )}
          </li>
        )}
      </RepeatList>
    </details>
  );
}
