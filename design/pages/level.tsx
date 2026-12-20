import { useState } from "react";
import { endWhen, otherwise, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface LevelPageRung {
  id: string;
  title: string;
  band: string;
  value: string;
  is_current: boolean;
}

export interface LevelFixture {
  site_name: string;
  heading: string;
  lede: string;
  current_label: string;
  level_name: string;
  any_level_label: string;
  submit_label: string;
  band_label: string;
  rungs: LevelPageRung[];
}

export const levelFixture: Record<Locale, LevelFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ระดับ",
    lede: "เลือกระดับที่คุณต้องการฝึกบนมาตรวัดความยากเดียวกัน",
    current_label: "ระดับปัจจุบัน",
    level_name: "ค่าย 1",
    any_level_label: "ทุกระดับ",
    submit_label: "เลือกระดับนี้",
    band_label: "ระดับความยาก",
    rungs: [
      { id: "toi-zero", title: "TOI-Zero", band: "800–1400", value: "800-1400", is_current: false },
      { id: "camp-1", title: "Camp 1", band: "1500–1800", value: "1500-1800", is_current: true },
      { id: "camp-2", title: "Camp 2", band: "1900–2400", value: "1900-2400", is_current: false },
      { id: "toi-ioi", title: "TOI-IOI", band: "2500–3500", value: "2500-3500", is_current: false },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "Level",
    lede: "Pick the rung you want to work at across the single difficulty scale.",
    current_label: "Current level",
    level_name: "Camp 1",
    any_level_label: "All levels",
    submit_label: "Select level",
    band_label: "Difficulty",
    rungs: [
      { id: "toi-zero", title: "TOI-Zero", band: "800–1400", value: "800-1400", is_current: false },
      { id: "camp-1", title: "Camp 1", band: "1500–1800", value: "1500-1800", is_current: true },
      { id: "camp-2", title: "Camp 2", band: "1900–2400", value: "1900-2400", is_current: false },
      { id: "toi-ioi", title: "TOI-IOI", band: "2500–3500", value: "2500-3500", is_current: false },
    ],
  },
};

const placeholderRung: LevelPageRung = {
  id: "rung",
  title: "",
  band: "",
  value: "",
  is_current: false,
};

export function Level({ mode, data }: { mode: Mode; data: LevelFixture }) {
  const [selectedId, setSelectedId] = useState(
    data.rungs.find((rung) => rung.is_current)?.id ?? "",
  );
  const currentRung = data.rungs.find((rung) => rung.id === selectedId);
  const displayedName = mode === "template" ? data.level_name : currentRung?.title ?? "";

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="page-shell">
          <div className="page-head">
            <h1>{slot(mode, "heading", data.heading)}</h1>
            <p>{slot(mode, "lede", data.lede)}</p>
          </div>

          <div className="split-asymmetric">
            <div
              className="auth-aside"
              style={{ alignItems: "center", justifyContent: "center", alignSelf: "stretch", textAlign: "center" }}
            >
              <p className="m-0 opacity-70">{slot(mode, "current_label", data.current_label)}</p>
              <p className="m-0 text-xl font-bold">
                {mode === "template" ? (
                  <>
                    {when(mode, "has_level_name")}
                    {slot(mode, "level_name", data.level_name)}
                    {otherwise(mode)}
                    {slot(mode, "any_level_label", data.any_level_label)}
                    {endWhen(mode)}
                  </>
                ) : displayedName !== "" ? (
                  displayedName
                ) : (
                  data.any_level_label
                )}
              </p>
            </div>

            <FluidBox label={slot(mode, "heading", data.heading)}>
              <RepeatList
                mode={mode}
                tag="ul"
                className="list-none p-0 m-0"
                alias="rung"
                collection="levels"
                items={data.rungs}
                placeholder={placeholderRung}
              >
                {(rung) => {
                  const isCurrent = mode === "template" ? rung.is_current : rung.id === selectedId;
                  return (
                    <li className="rule-row py-4 flex flex-wrap items-center justify-between gap-4">
                      <div className="grid gap-1">
                        <span className="font-bold">
                          {slot(mode, "rung.title", rung.title)}
                        </span>
                        <span className="digits opacity-70">
                          {slot(mode, "band_label", data.band_label)} {slot(mode, "rung.band", rung.band)}
                        </span>
                      </div>
                      <form
                        method="post"
                        action="/level"
                        onSubmit={
                          mode === "template"
                            ? undefined
                            : (event) => {
                                event.preventDefault();
                                setSelectedId(rung.id);
                              }
                        }
                      >
                        <input type="hidden" name="level" value={slot(mode, "rung.id", rung.id)} />
                        {mode === "template" ? (
                          <>
                            {when(mode, "rung.is_current")}
                            <Button variant="primary" type="button" style={{ minWidth: "21ch" }}>
                              {slot(mode, "current_label", data.current_label)}
                            </Button>
                            {otherwise(mode)}
                            <Button variant="outline" style={{ minWidth: "21ch" }}>
                              {slot(mode, "submit_label", data.submit_label)}
                            </Button>
                            {endWhen(mode)}
                          </>
                        ) : isCurrent ? (
                          <Button variant="primary" type="button" style={{ minWidth: "21ch" }}>
                            {data.current_label}
                          </Button>
                        ) : (
                          <Button variant="outline" style={{ minWidth: "21ch" }}>
                            {data.submit_label}
                          </Button>
                        )}
                      </form>
                    </li>
                  );
                }}
              </RepeatList>
            </FluidBox>
          </div>
        </div>
      }
    />
  );
}
