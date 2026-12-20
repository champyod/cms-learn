import { endWhen, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import type { PageFixture, StageFixture, TrackFixture } from "../fixtures.ts";
import { Button } from "../components/Button.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import { useLocale } from "../locale.tsx";

const placeholderStage: StageFixture = {
  id: "s",
  title_en: "",
  title_th: "",
  difficulty_min: 0,
  difficulty_max: 0,
  tags: ["tag"],
  done: 0,
  total: 0,
  has_next: false,
  next_id: "",
  next_title: "",
  is_finished: false,
  is_empty: false,
};

const placeholderTrack: TrackFixture = {
  id: "t",
  title_en: "",
  title_th: "",
  description_en: "",
  description_th: "",
  stages: [],
};

export function Curriculum({ mode, data }: { mode: Mode; data: PageFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={<Body mode={mode} data={data} />}
    />
  );
}

function Body({ mode, data }: { mode: Mode; data: PageFixture }) {
  const locale = useLocale();
  const trackTitle = (track: TrackFixture): string =>
    locale === "en" && track.title_en ? track.title_en : track.title_th;
  const trackDescription = (track: TrackFixture): string =>
    locale === "en" && track.description_en ? track.description_en : track.description_th;
  return (
    <div className="page-shell">
      <div className="page-head">
        <h1>{slot(mode, "heading", data.heading)}</h1>
        <p>{slot(mode, "lede", data.lede)}</p>
      </div>

      <RepeatList
        mode={mode}
        tag="ul"
        className="flex flex-col gap-8 p-0 m-0 list-none"
        alias="track"
        collection="tracks"
        items={data.tracks}
        placeholder={placeholderTrack}
      >
        {(track) => (
          <li id={slot(mode, "track.id", track.id)}>
            <FluidBox label={slot(mode, "track.title", trackTitle(track))}>
              <p className="m-0 mb-4 opacity-75">
                {slot(mode, "track.description", trackDescription(track))}
              </p>
              <StageList mode={mode} data={data} stages={track.stages} locale={locale} />
            </FluidBox>
          </li>
        )}
      </RepeatList>
    </div>
  );
}

function StageList({
  mode,
  data,
  stages,
  locale,
}: {
  mode: Mode;
  data: PageFixture;
  stages: StageFixture[];
  locale: "th" | "en";
}) {
  return (
    <RepeatList
      mode={mode}
      tag="ol"
      className="stage-grid"
      alias="stage"
      collection="track.stages"
      items={stages}
      placeholder={placeholderStage}
    >
      {(stage) => (
        <li className="stage-row">
          <div className="stage-row-head">
            <h3 className="stage-row-title">
              {slot(mode, "stage.title", locale === "en" && stage.title_en ? stage.title_en : stage.title_th)}
            </h3>
            <span className="digits text-sm opacity-70">
              {slot(mode, "band_label", data.band_label)}{" "}
              {slot(mode, "stage.difficulty_min", String(stage.difficulty_min))}&ndash;
              {slot(mode, "stage.difficulty_max", String(stage.difficulty_max))}
            </span>
          </div>
          <RepeatList
            mode={mode}
            tag="ul"
            className="flex flex-wrap gap-1.5 list-none p-0 m-0"
            alias="tag"
            collection="stage.tags"
            items={stage.tags}
            placeholder="tag"
          >
            {(tag) => <li className="tag-chip">{slot(mode, "tag", tag)}</li>}
          </RepeatList>
          {mode === "template" ? (
            <>
              {when(mode, "has_learner")}
              <p className="m-0 text-sm opacity-70 digits">
                {slot(mode, "done_label", data.done_label)}{" "}
                {slot(mode, "stage.done", String(stage.done))}/
                {slot(mode, "stage.total", String(stage.total))}
              </p>
              {when(mode, "stage.has_next")}
              <p className="m-0 text-sm">
                {slot(mode, "next_label", data.next_label)}:{" "}
                <a className="link link-hover" href={"/tasks/" + slot(mode, "stage.next_id", stage.next_id)}>
                  {slot(mode, "stage.next_title", stage.next_title)}
                </a>
              </p>
              {endWhen(mode)}
              {when(mode, "not stage.has_next")}
              {when(mode, "stage.is_empty")}
              <p className="m-0 text-sm opacity-70">{slot(mode, "empty_stage_label", data.empty_stage_label)}</p>
              {endWhen(mode)}
              {when(mode, "stage.is_finished")}
              <p className="m-0 text-sm opacity-70">
                {slot(mode, "finished_label", data.finished_label)}
              </p>
              {endWhen(mode)}
              {when(mode, "not stage.is_finished")}
              {when(mode, "not stage.is_empty")}
              <p className="m-0 text-sm opacity-70">{slot(mode, "no_next_label", data.no_next_label)}</p>
              {endWhen(mode)}
              {endWhen(mode)}
              {endWhen(mode)}
              {endWhen(mode)}
            </>
          ) : data.has_learner ? (
            <>
              <div className="flex items-center gap-3">
                <span className="digits text-sm opacity-70 whitespace-nowrap">
                  {slot(mode, "done_label", data.done_label)}{" "}
                  {slot(mode, "stage.done", String(stage.done))}/
                  {slot(mode, "stage.total", String(stage.total))}
                </span>
                <div className="stage-bar" aria-hidden="true">
                  <span style={{ width: `${stage.total > 0 ? Math.min(100, Math.round((stage.done / stage.total) * 100)) : 0}%` }} />
                </div>
              </div>
              {stage.has_next ? (
                <p className="m-0 text-sm">
                  {slot(mode, "next_label", data.next_label)}:{" "}
                  <a className="link link-hover" href={"/tasks/" + stage.next_id}>
                    {stage.next_title}
                  </a>
                </p>
              ) : stage.is_empty ? (
                <p className="m-0 text-sm opacity-70">{data.empty_stage_label}</p>
              ) : stage.is_finished ? (
                <p className="m-0 text-sm opacity-70">{data.finished_label}</p>
              ) : (
                <p className="m-0 text-sm opacity-70">{data.no_next_label}</p>
              )}
            </>
          ) : null}
          <div className="pt-2">
            <Button
              size="sm"
              variant="outline"
              href={"/tasks?track=" + slot(mode, "track.id", "t") + "&stage=" + slot(mode, "stage.id", "s")}
            >
              {slot(mode, "start_label", data.start_label)}
            </Button>
          </div>
        </li>
      )}
    </RepeatList>
  );
}
