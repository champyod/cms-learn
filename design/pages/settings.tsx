import { renderToStaticMarkup } from "react-dom/server";
import { endWhen, loopEnd, loopStart, otherwise, slot, when, type Mode } from "../slots.ts";
import {
  groupOf,
  groupLabel,
  type SettingsFixture,
  type SettingEntry,
  settingLabel,
} from "../catalogue.ts";
import { RepeatList } from "../repeat.tsx";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import { useLocale } from "../locale.tsx";
import { uiStrings } from "../strings.ts";

// The settings form, generated from the catalogue rather than written per key: adding a setting is a change
// to deploy/catalogue/settings.json and nothing else.
//
// A key's first segment is its group, and one request renders one group: the group travels in the query
// string, the controller passes that group's entries as `settings`, and the form posts only what it showed.
// The nav is the other half of that contract — `groups` and `active_group` — so a reader can reach a group
// the current request did not render.
//
// A secret is the one field with a rule attached. Its value is never rendered — the field arrives empty, a
// change replaces it, and the page says so. The branch that enforces this is emitted into the template, so
// the rule lives in one place and applies to every secret the catalogue declares.

interface SettingsGroup {
  key: string;
  settings: SettingEntry[];
}

/// Splits the catalogue by first key segment, keeping the order the catalogue declares.
function groupSettings(settings: SettingEntry[]): SettingsGroup[] {
  const groups: SettingsGroup[] = [];
  for (const setting of settings) {
    const key = groupOf(setting.key);
    const existing = groups.find((group) => group.key === key);
    if (existing === undefined) {
      groups.push({ key, settings: [setting] });
      continue;
    }
    existing.settings.push(setting);
  }
  return groups;
}

export function Settings({ mode, data }: { mode: Mode; data: SettingsFixture }) {
  const groups = groupSettings(data.settings);
  const active = groups.find((group) => group.key === data.group) ?? groups[0];
  const locale = useLocale();
  const ui = uiStrings(locale);

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.title}
      body={
        <div className="page-shell">
          <div className="page-head">
            <h1>{slot(mode, "title", data.title)}</h1>
            <p>{slot(mode, "lede", data.lede)}</p>
          </div>
          <p className="mb-4 text-sm opacity-65">{slot(mode, "unread_note", ui.unread_note)}</p>

          <div className="settings-shell">
            <GroupNav mode={mode} groups={groups} active={active?.key ?? ""} />

            <FluidBox label={mode === "template" ? slot(mode, "active_group", "") : active === undefined ? slot(mode, "title", data.title) : groupLabel(active.key, locale)}>
              <form
                className="settings-rows"
                method="post"
                action={slot(mode, "action", "/settings")}
                onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}
              >
                <RepeatList
                  mode={mode}
                  tag="div"
                  className="contents"
                  alias="setting"
                  collection="settings"
                  items={active === undefined ? [] : active.settings}
                  placeholder={placeholderSetting}
                >
                  {(setting) => <Field mode={mode} setting={setting} />}
                </RepeatList>
                <div className="pt-4">
                  <Button>{slot(mode, "submit_label", data.submit_label)}</Button>
                </div>
              </form>
            </FluidBox>
          </div>
        </div>
      }
    />
  );
}

/// One link per group. The selected group is a query parameter rather than a path segment, so the form's
/// action and the nav share the same address and no second route has to exist.
function GroupNav({ mode, groups, active }: { mode: Mode; groups: SettingsGroup[]; active: string }) {
  const locale = useLocale();
  if (mode === "template") {
    return <nav className="settings-rail" dangerouslySetInnerHTML={{ __html: templateNav(locale) }} />;
  }
  return (
    <nav className="settings-rail">
      {groups.map((group) => (
        <a
          key={group.key}
          className={group.key === active ? "is-active" : undefined}
          href={`?group=${group.key}`}
        >
          {groupLabel(group.key, locale)}
        </a>
      ))}
    </nav>
  );
}

function templateNav(locale: "th" | "en"): string {
  const mode: Mode = "template";
  const link = (isActive: boolean): string =>
    renderToStaticMarkup(
      <a className={isActive ? "is-active" : undefined} href="?group={{ group.key }}">
        {slot(mode, "group.label", groupLabel("", locale))}
      </a>,
    );
  const branch =
    when(mode, "group.key == active_group") + link(true) + otherwise(mode) + link(false) + endWhen(mode);
  return loopStart(mode, "group", "groups") + branch + loopEnd(mode);
}

const SECRET_HINT = "ปล่อยว่างไว้เพื่อคงค่าเดิม";

/// The four facts the page states about a field, derived the way the route derives them: the key's first
/// segment, the tier's capability, the reload class's sentence, and whether the value is sealed.
function scopeOf(key: string): string {
  const separator = key.indexOf(".");
  return separator === -1 ? key : key.slice(0, separator);
}

function permissionOf(tier: string): string {
  return tier === "secret" ? "settings:secret_write" : "settings:write";
}

function sealedOf(tier: string): boolean {
  return tier === "secret";
}

/// The row a template-mode render is built from. Its tier is the secret one, so the generated block carries
/// the branch; the placeholder's own text never reaches the output because every text node in the row is a
/// slot.
const placeholderSetting: SettingEntry = {
  key: "setting.key",
  kind: "text",
  tier: "secret",
  default: "",
  reload: "cold",
};

function Field({ mode, setting }: { mode: Mode; setting: SettingEntry }) {
  // The field's id is its key in both renderings: the template can only echo `setting.key`, so deriving a
  // different shape here would give the design page and the shipped page different ids for the same field.
  const id = setting.key;
  const locale = useLocale();
  const ui = uiStrings(locale);
  const effect = setting.reload === "hot" ? ui.effect_hot : ui.effect_cold;

  if (mode === "template") {
    return <div className="settings-row form-control" dangerouslySetInnerHTML={{ __html: templateRow() }} />;
  }
  return (
    <div className="settings-row form-control">
      <Label id={id} entry={setting} />
      <Facts entry={setting} effect={effect} sealed={ui.stored_sealed} />
      {setting.tier === "secret" ? <SecretInput id={id} hint={ui.secret_hint} /> : <PlainInput id={id} setting={setting} />}
    </div>
  );
}

function Facts({ entry, effect, sealed }: { entry: SettingEntry; effect: string; sealed: string }) {
  const scope = scopeOf(entry.key);
  const permission = permissionOf(entry.tier);
  return (
    <p
      className="mb-1 text-xs opacity-70"
      data-scope={scope}
      data-permission={permission}
      data-effect={effect}
      data-sealed={sealedOf(entry.tier)}
    >
      {scope} · {permission} · {effect}
      {sealedOf(entry.tier) ? sealed : ""}
    </p>
  );
}

function Label({ id, entry }: { id: string; entry: SettingEntry }) {
  const locale = useLocale();
  return (
    <label className="label" htmlFor={id}>
      <span className="label-text">{settingLabel(entry.key, locale)}</span>
      <span className="label-text-alt font-mono opacity-60">
        {entry.key} · {entry.tier}
      </span>
    </label>
  );
}

function SecretInput({ id, hint }: { id: string; hint: string }) {
  return (
    <>
      <input
        id={id}
        name={id}
        type="password"
        className="input input-bordered w-full"
        autoComplete="new-password"
      />
      <label className="label">
        <span className="label-text-alt">{hint}</span>
      </label>
    </>
  );
}

function PlainInput({ id, setting }: { id: string; setting: SettingEntry }) {
  if (setting.kind === "bool") {
    return <input id={id} name={setting.key} type="checkbox" className="toggle" defaultChecked={setting.default === "true"} />;
  }
  return (
    <input id={id} name={setting.key} type="text" className="input input-bordered w-full" defaultValue={setting.default} />
  );
}

/// The template-mode row: the same markup, with the tier branch emitted around the input. The password input
/// carries no `value` attribute at all — that is the read-back rule, expressed once.
function templateRow(): string {
  const mode: Mode = "template";
  const label = renderToStaticMarkup(
    <label className="label" htmlFor={slot(mode, "setting.key", "x")}>
      <span className="label-text">{slot(mode, "setting.description", "")}</span>
      <span className="label-text-alt font-mono opacity-60">
        {slot(mode, "setting.key", "")} · {slot(mode, "setting.tier", "")}
      </span>
    </label>,
  );
  const facts = renderToStaticMarkup(
    <p
      className="mb-1 text-xs opacity-70"
      data-scope={slot(mode, "setting.scope", "scope")}
      data-permission={slot(mode, "setting.permission", "permission")}
      data-effect={slot(mode, "setting.effect", "effect")}
      data-sealed={slot(mode, "setting.sealed", "false")}
    >
      {slot(mode, "setting.scope", "scope")}
      {" · "}
      {slot(mode, "setting.permission", "permission")}
      {" · "}
      {slot(mode, "setting.effect", "effect")}
      {when(mode, "setting.sealed")}
      {" · stored sealed"}
      {endWhen(mode)}
    </p>,
  );
  const secret = renderToStaticMarkup(
    <>
      <input
        id={slot(mode, "setting.key", "x")}
        name={slot(mode, "setting.key", "")}
        type="password"
        className="input input-bordered w-full"
        autoComplete="new-password"
      />
      <label className="label">
        <span className="label-text-alt">{slot(mode, "secret_hint", SECRET_HINT)}</span>
      </label>
    </>,
  );
  const plain = renderToStaticMarkup(
    <input
      id={slot(mode, "setting.key", "x")}
      name={slot(mode, "setting.key", "")}
      type="text"
      className="input input-bordered w-full"
      defaultValue={slot(mode, "setting.value", "")}
    />,
  );
  return (
    label +
    facts +
    when(mode, 'setting.tier == "secret"') +
    secret +
    otherwise(mode) +
    plain +
    endWhen(mode)
  );
}
