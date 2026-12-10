import { endWhen, loopEnd, loopStart, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { LanguagePicker } from "./LanguagePicker.tsx";
import { useLocale } from "../locale.tsx";
import { uiStrings } from "../strings.ts";

export interface TopBarProps {
  mode: Mode;
  site_name: string;
}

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

export function TopBar({ mode, site_name }: TopBarProps) {
  const locale = useLocale();
  const ui = uiStrings(locale);
  const currentRung = meterRungs.find((rung) => rung.is_current);
  return (
    <header className="navbar mx-auto max-w-5xl gap-4 border-b border-base-300 px-4">
      <a className="font-semibold tracking-tight" href="/">
        {site_name}
      </a>
      <nav className="ms-auto flex items-center gap-3 text-sm">
        <a className="link link-hover" href="/">
          {slot(mode, "nav.curriculum", ui.nav_curriculum)}
        </a>
        <a className="link link-hover" href="/tasks">
          {slot(mode, "nav.tasks", ui.nav_tasks)}
        </a>
        <a className="link link-hover" href="/progress">
          {slot(mode, "nav.progress", ui.nav_progress)}
        </a>
        <form className="flex items-center" action="/tasks" method="get" role="search">
          {/* The one other field a reader types in: the same prompt line, so a search and a sign-in look
              like the same control rather than two products' inputs. */}
          <span className="prompt-line text-sm">
            <span className="prompt-mark" aria-hidden="true">&rsaquo;</span>
            <input
              className="text-sm"
              type="search"
              name="q"
              placeholder={slot(mode, "nav.search", ui.nav_search)}
              aria-label={slot(mode, "nav.search_label", ui.nav_search_label)}
            />
          </span>
        </form>
        <a className="btn btn-sm btn-primary" href="/signin">
          {slot(mode, "nav.sign_in", ui.nav_sign_in)}
        </a>
        {when(mode, "has_level_meter")}
        <details className="dropdown dropdown-end">
          <summary className="btn btn-ghost btn-sm gap-2" title={slot(mode, "nav.level", ui.nav_level)}>
            <RepeatList
              mode={mode}
              tag="span"
              className="flex items-end gap-0.5"
              alias="rung"
              collection="levels"
              items={meterRungs}
              placeholder={placeholderRung}
            >
              {(rung) => (
                <span className="flex h-4 w-1.5 items-end rounded-sm border border-base-content/20">
                  {mode === "template" ? (
                    <>
                      {when(mode, "rung.is_current")}
                      <span className="h-full w-full rounded-sm bg-primary" />
                      {endWhen(mode)}
                    </>
                  ) : (
                    rung.is_current && <span className="h-full w-full rounded-sm bg-primary" />
                  )}
                </span>
              )}
            </RepeatList>
            <span className="text-xs opacity-70">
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
                slot(mode, "level_name", currentRung?.title ?? ui.level_name)
              )}
            </span>
          </summary>
          <RepeatList
            mode={mode}
            tag="ul"
            className="dropdown-content menu z-10 mt-2 w-52 rounded-box bg-base-200 p-2 text-sm"
            alias="rung"
            collection="levels"
            items={meterRungs}
            placeholder={placeholderRung}
          >
            {(rung) => (
              <li>
                <form method="post" action="/level">
                  <input type="hidden" name="level" value={slot(mode, "rung.id", rung.id)} />
                  <button className="btn btn-ghost btn-sm w-full justify-between" type="submit">
                    <span>{slot(mode, "rung.title", rung.title)}</span>
                    <span className="opacity-60">{slot(mode, "rung.band", rung.band)}</span>
                  </button>
                </form>
              </li>
            )}
          </RepeatList>
        </details>
        {endWhen(mode)}
        <LanguagePicker mode={mode} />
      </nav>
    </header>
  );
}
