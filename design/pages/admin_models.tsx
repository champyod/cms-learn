import { useState } from "react";
import { endWhen, loopEnd, loopStart, otherwise, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import type { ModelRow, ModelsFixture } from "../fixtures.ts";

// The model records the worker calls. A model is data, not a protocol frozen in code (ADR 0055): the page
// lists what the table holds, offers enable, disable and make-default per row, and adds a record with its
// key entered once. The key is written sealed and never rendered, so the form has no value to echo.
//
// The state cell is three independent branches and the action cell is two forms, because Inja compares one
// model at a time: the markers sit inside the cells, never around a wrapper that would change the table.

const placeholderModel: ModelRow = {
  name: "",
  base_url: "",
  protocol: "",
  model_id: "",
  is_default: false,
  enabled: false,
};

export function AdminModels({ mode, data }: { mode: Mode; data: ModelsFixture }) {
  const [models, setModels] = useState(data.models);
  const switchModel = (name: string, verb: string) => {
    setModels((current) =>
      current.map((model) => {
        if (model.name !== name) return model;
        if (verb === "enable") return { ...model, enabled: true };
        if (verb === "disable") return { ...model, enabled: false };
        return { ...model, is_default: true, enabled: true };
      }),
    );
  };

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
          {when(mode, "has_notice")}
          <p className="mb-4 text-sm opacity-80">{slot(mode, "notice", data.notice)}</p>
          {endWhen(mode)}

          <div className="grid gap-8">
            <FluidBox label={slot(mode, "list_title", data.list_title)}>
              <div className="overflow-x-auto">
                <table className="data-table">
                  <thead>
                    <tr>
                      <th>{slot(mode, "name_label", data.name_label)}</th>
                      <th>{slot(mode, "address_label", data.address_label)}</th>
                      <th>{slot(mode, "protocol_label", data.protocol_label)}</th>
                      <th>{slot(mode, "model_label", data.model_label)}</th>
                      <th>{slot(mode, "state_label", data.state_label)}</th>
                      <th />
                    </tr>
                  </thead>
                  <RepeatList
                    mode={mode}
                    tag="tbody"
                    alias="model"
                    collection="models"
                    items={mode === "template" ? data.models : models}
                    placeholder={placeholderModel}
                  >
                    {(model) => (
                      <tr>
                        <td className="font-mono">{slot(mode, "model.name", model.name)}</td>
                        <td className="font-mono">{slot(mode, "model.base_url", model.base_url)}</td>
                        <td>{slot(mode, "model.protocol", model.protocol)}</td>
                        <td className="font-mono">{slot(mode, "model.model_id", model.model_id)}</td>
                        <td>
                          {mode === "template" ? (
                            <span className="flex flex-wrap gap-2">
                              {when(mode, "model.is_default")}
                              <span className="tag-chip is-selected">{slot(mode, "default_label", data.default_label)}</span>
                              {endWhen(mode)}
                              {when(mode, "model.enabled")}
                              <span className="tag-chip">{slot(mode, "enabled_label", data.enabled_label)}</span>
                              {endWhen(mode)}
                              {when(mode, "not model.enabled")}
                              <span className="tag-chip">{slot(mode, "disabled_label", data.disabled_label)}</span>
                              {endWhen(mode)}
                            </span>
                          ) : (
                            <span className="flex flex-wrap gap-2">
                              {model.is_default ? <span className="tag-chip is-selected">{data.default_label}</span> : null}
                              <span className="tag-chip">{model.enabled ? data.enabled_label : data.disabled_label}</span>
                            </span>
                          )}
                        </td>
                        <td className="text-right whitespace-nowrap">
                          {mode === "template" ? (
                            <>
                              <form className="inline" action={slot(mode, "action", data.action)} method="post">
                                <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                                <input type="hidden" name="model" value={slot(mode, "model.name", model.name)} />
                                <input type="hidden" name="verb" value="{% if model.enabled %}disable{% else %}enable{% endif %}" />
                                <Button size="xs">
                                  {when(mode, "model.enabled")}
                                  {slot(mode, "disable_label", data.disable_label)}
                                  {otherwise(mode)}
                                  {slot(mode, "enable_label", data.enable_label)}
                                  {endWhen(mode)}
                                </Button>
                              </form>
                              {when(mode, "not model.is_default")}
                              <form className="inline ms-2" action={slot(mode, "action", data.action)} method="post">
                                <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                                <input type="hidden" name="model" value={slot(mode, "model.name", model.name)} />
                                <input type="hidden" name="verb" value="default" />
                                <Button size="xs" variant="outline">
                                  {slot(mode, "pick_label", data.pick_label)}
                                </Button>
                              </form>
                              {endWhen(mode)}
                            </>
                          ) : (
                            <>
                              <form
                                className="inline"
                                onSubmit={(event) => {
                                  event.preventDefault();
                                  switchModel(model.name, model.enabled ? "disable" : "enable");
                                }}
                              >
                                <Button size="xs">
                                  {model.enabled ? data.disable_label : data.enable_label}
                                </Button>
                              </form>
                              {model.is_default ? null : (
                                <form
                                  className="inline ms-2"
                                  onSubmit={(event) => {
                                    event.preventDefault();
                                    switchModel(model.name, "default");
                                  }}
                                >
                                  <Button size="xs" variant="outline">
                                    {data.pick_label}
                                  </Button>
                                </form>
                              )}
                            </>
                          )}
                        </td>
                      </tr>
                    )}
                  </RepeatList>
                </table>
              </div>
              {mode === "template" ? (
                <>
                  {when(mode, "has_no_models")}
                  <p className="mt-4 opacity-70">{slot(mode, "empty_label", data.empty_label)}</p>
                  {endWhen(mode)}
                </>
              ) : (
                models.length === 0 && <p className="mt-4 opacity-70">{data.empty_label}</p>
              )}
            </FluidBox>

            <FluidBox label={slot(mode, "add_title", data.add_title)}>
              <form
                className="grid gap-4 max-w-xl"
                action={slot(mode, "action", data.action)}
                method="post"
                onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}
              >
                <input type="hidden" name="csrf_token" value={slot(mode, "csrf_token", data.csrf_token)} />
                <input type="hidden" name="verb" value="add" />
                <Field mode={mode} label={slot(mode, "name_label", data.name_label)} name="name" required />
                <Field
                  mode={mode}
                  label={slot(mode, "address_label", data.address_label)}
                  name="base_url"
                  kind="url"
                  required
                />
                <label className="grid gap-1">
                  <span className="label-text">{slot(mode, "protocol_label", data.protocol_label)}</span>
                  <select
                    className="select select-bordered w-full"
                    name="protocol"
                    dangerouslySetInnerHTML={{ __html: protocolOptions(mode, data.protocols) }}
                  />
                </label>
                <Field mode={mode} label={slot(mode, "model_label", data.model_label)} name="model_id" required />
                <label className="grid gap-1">
                  <span className="label-text">{slot(mode, "key_label", data.key_label)}</span>
                  <input
                    className="input input-bordered w-full"
                    type="password"
                    autoComplete="new-password"
                    name="key"
                    required
                  />
                  <span className="label-text-alt opacity-60">{slot(mode, "key_hint", data.key_hint)}</span>
                </label>
                <label className="flex items-center gap-2 cursor-pointer">
                  <input type="checkbox" is-="checkbox" name="is_default" value="true" />
                  <span className="label-text">{slot(mode, "make_default_label", data.make_default_label)}</span>
                </label>
                <Button className="w-fit">{slot(mode, "add_label", data.add_label)}</Button>
              </form>
            </FluidBox>
          </div>
        </div>
      }
    />
  );
}

/// The protocol choices as Inja: a loop over `protocols` in template mode, the fixture's options in design mode.
/// A map over the fixture cannot emit the loop, which left the template with one option and an unbound variable.
function protocolOptions(mode: Mode, protocols: string[]): string {
  if (mode === "template") {
    const template: Mode = "template";
    const option = `<option value="${slot(template, "protocol", "")}">${slot(template, "protocol", "")}</option>`;
    return loopStart(template, "protocol", "protocols") + option + loopEnd(template);
  }
  return protocols.map((protocol) => `<option value="${protocol}">${protocol}</option>`).join("");
}

interface FieldProps {
  mode: Mode;
  label: string;
  name: string;
  kind?: "text" | "url";
  required?: boolean;
}

function Field({ mode, label, name, kind = "text", required = false }: FieldProps) {
  return (
    <label className="grid gap-1">
      <span className="label-text">{label}</span>
      <input
        className="input input-bordered w-full"
        type={kind}
        name={name}
        required={required}
        pattern={name === "name" ? "[a-z][a-z0-9_-]{0,63}" : undefined}
      />
    </label>
  );
}
