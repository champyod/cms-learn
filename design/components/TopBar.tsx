import { endWhen, otherwise, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { useLocale, useSetLocale, type Locale } from "../locale.tsx";
import { uiStrings } from "../strings.ts";

// The top bar, ported from the AI-studio source, which is its source of truth: a surface strip with the
// brand, three plain links, the prompt-line search, the solid sign-in button, the camp meter as four
// inline bars, the TH/EN switch and the ◑ face toggle.
//
// The camp meter keeps its switcher: the bars are display-only exactly as the source draws them, and the
// label is a button that opens the level list, so a learner can still switch without leaving the bar.
// Without a learner the meter is absent (has_level_meter), the same condition the shell model sets.

interface RungChoice {
  id: string;
  title: string;
  band: string;
  value: string;
  is_current: boolean;
}

const meterRungs: RungChoice[] = [
  { id: "toi-zero", title: "TOI-Zero", band: "800–1400", value: "800-1400", is_current: false },
  { id: "camp-1", title: "Camp 1", band: "1500–1800", value: "1500-1800", is_current: true },
  { id: "camp-2", title: "Camp 2", band: "1900–2400", value: "1900-2400", is_current: false },
  { id: "toi-ioi", title: "TOI-IOI", band: "2500–3500", value: "2500-3500", is_current: false },
];

const placeholderRung: RungChoice = {
  id: "r",
  title: "",
  band: "",
  value: "",
  is_current: false,
};

const LOCALES: { code: Locale; label: string }[] = [
  { code: "th", label: "TH" },
  { code: "en", label: "EN" },
];

const placeholderLocale = LOCALES[0];

export function TopBar({ mode, site_name }: TopBarProps) {
  const locale = useLocale();
  const setLocale = useSetLocale();
  const ui = uiStrings(locale);
  return (
    <header className="topbar">
      <div className="topbar-inner">
        <a href="/" className="tb-brand">
          {site_name}
        </a>

        <div className="tb-right">
          <nav className="tb-nav" aria-label="Primary">
            <a href="/curriculum">{slot(mode, "nav.curriculum", ui.nav_curriculum)}</a>
            <a href="/tasks">{slot(mode, "nav.tasks", ui.nav_tasks)}</a>
            <a href="/progress">{slot(mode, "nav.progress", ui.nav_progress)}</a>
          </nav>

          <form className="tb-search" action="/tasks" method="get" role="search">
            <span className="tb-prompt" aria-hidden="true">
              ›
            </span>
            <input
              type="search"
              className="tb-input"
              name="q"
              placeholder={slot(mode, "nav.search", ui.nav_search)}
              aria-label={slot(mode, "nav.search_label", ui.nav_search_label)}
            />
          </form>

          {mode === "template" ? (
            <>
              {when(mode, "is_signed_in")}
              <form className="tb-signout-form" action="/signout" method="post">
                <button type="submit" className="tb-signout">
                  {slot(mode, "nav.sign_out", ui.nav_sign_out)}
                </button>
              </form>
              {otherwise(mode)}
              <a className="tb-signin" href="/signin">
                {slot(mode, "nav.sign_in", ui.nav_sign_in)}
              </a>
              {endWhen(mode)}
            </>
          ) : (
            <a className="tb-signin" href="/signin">
              {slot(mode, "nav.sign_in", ui.nav_sign_in)}
            </a>
          )}

          {when(mode, "has_level_meter")}
          <details className="tb-camp">
            <summary className="tb-camp-summary" title={slot(mode, "nav.level", ui.nav_level)}>
              <span className="tb-bars" aria-hidden="true">
                <RepeatList
                  mode={mode}
                  tag="span"
                  className="contents"
                  alias="rung"
                  collection="levels"
                  items={meterRungs}
                  placeholder={placeholderRung}
                >
                  {(rung) => (
                    <span className={mode === "template" ? undefined : rung.is_current ? "is-on" : undefined}>
                      {mode === "template" ? (
                        <>
                          {when(mode, "rung.is_current")}
                          {endWhen(mode)}
                        </>
                      ) : null}
                    </span>
                  )}
                </RepeatList>
              </span>
              <span className="tb-camp-label">
                {mode === "template" ? (
                  <>
                    {when(mode, "has_level_name")}
                    {slot(mode, "level_name", ui.level_name)}
                    {endWhen(mode)}
                    {when(mode, "not has_level_name")}
                    {slot(mode, "any_level_label", ui.any_level_label)}
                    {endWhen(mode)}
                  </>
                ) : (
                  slot(mode, "level_name", meterRungs.find((rung) => rung.is_current)?.title ?? ui.level_name)
                )}
              </span>
            </summary>
            <ul className="tb-camp-menu">
              <RepeatList
                mode={mode}
                tag="span"
                className="contents"
                alias="rung"
                collection="levels"
                items={meterRungs}
                placeholder={placeholderRung}
              >
                {(rung) => (
                  <li>
                    <form method="post" action="/level">
                      <input type="hidden" name="level" value={slot(mode, "rung.id", rung.id)} />
                      <button type="submit" className="tb-camp-option">
                        <span>{slot(mode, "rung.title", rung.title)}</span>
                        <span className="digits">{slot(mode, "rung.band", rung.band)}</span>
                      </button>
                    </form>
                  </li>
                )}
              </RepeatList>
              <li className="tb-camp-link">
                <a className="tb-camp-option" href="/level">
                  <span>{slot(mode, "nav.level", ui.nav_level)}</span>
                </a>
              </li>
            </ul>
          </details>
          {endWhen(mode)}

          <div className="tb-lang-switch" role="radiogroup" aria-label="Language">
            <RepeatList
              mode={mode}
              tag="span"
              className="contents"
              alias="locale"
              collection="locales"
              items={LOCALES}
              placeholder={placeholderLocale}
            >
              {(option) => {
                const checked =
                  mode === "template" ? "false" : option.code === locale ? "true" : "false";
                const ariaChecked = slot(mode, "locale.is_current", checked);
                return (
                  <button
                    type="button"
                    className="tb-lang-opt"
                    role="radio"
                    aria-checked={ariaChecked === "true"}
                    data-lang={slot(mode, "locale.code", option.code)}
                    onClick={(event) => {
                      if (setLocale !== null) {
                        event.preventDefault();
                        setLocale(option.code);
                      }
                    }}
                  >
                    {slot(mode, "locale.label", option.label)}
                  </button>
                );
              }}
            </RepeatList>
          </div>

          <button type="button" className="tb-theme-toggle" aria-label="Toggle dark and light face" title="Toggle theme">
            ◑
          </button>
        </div>
      </div>
    </header>
  );
}

export interface TopBarProps {
  mode: Mode;
  site_name: string;
}
