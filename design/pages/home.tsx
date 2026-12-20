import { endWhen, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import type { LandingFixture, LandingFeature } from "../fixtures.ts";
import { Layout } from "./layout.tsx";

export function Home({ mode, data }: { mode: Mode; data: LandingFixture }) {
  return (
    <Layout mode={mode} site_name={data.site_name} heading={data.hero_title} body={<Body mode={mode} data={data} />} />
  );
}

function Body({ mode, data }: { mode: Mode; data: LandingFixture }) {
  return (
    <>
      <HeroBox mode={mode} data={data} />
      <FeatureMarquee mode={mode} data={data} />
    </>
  );
}

function HeroBox({ mode, data }: { mode: Mode; data: LandingFixture }) {
  return (
    <div box-="square" shear-="top" className="page-box">
      <canvas className="grid-canvas" aria-hidden="true" />

      <div className="landing-header">
        <span is-="badge" variant-="foreground0" className="edge-badge">
          {slot(mode, "hero_badge", data.hero_badge)}
        </span>
      </div>

      <main className="landing-content" is-="typography-block">
        <h1 className="title-double">{slot(mode, "hero_title", data.hero_title)}</h1>

        <div is-="separator" className="accent-separator" />

        <p className="intro-prose">
          {slot(mode, "prose_lead", data.prose_lead)}
          <mark className="accent-mark">{slot(mode, "prose_languages", data.prose_languages)}</mark>
          {slot(mode, "prose_after_languages", data.prose_after_languages)}
          <RepeatList
            mode={mode}
            tag="span"
            className="contents"
            alias="readout"
            collection="prose_readouts"
            items={data.prose_readouts}
            placeholder={placeholderReadout}
          >
            {(readout) => (
              <>
                {slot(mode, "readout.before", readout.before)}
                <span
                  is-="badge"
                  className="pixel-badge"
                  data-feature={slot(mode, "readout.feature", readout.feature)}
                  role="button"
                  tabIndex={0}
                >
                  {slot(mode, "readout.label", readout.label)}
                </span>
              </>
            )}
          </RepeatList>
          {slot(mode, "prose_before_judge", data.prose_before_judge)}
          <mark
            className="accent-mark"
            data-feature={slot(mode, "judge_feature", String(data.judge_feature))}
            role="button"
            tabIndex={0}
          >
            {slot(mode, "prose_judge", data.prose_judge)}
          </mark>
          {slot(mode, "prose_tail", data.prose_tail)}
        </p>
      </main>
    </div>
  );
}

function FeatureMarquee({ mode, data }: { mode: Mode; data: LandingFixture }) {
  return (
    <section className="marquee-viewport" aria-label={slot(mode, "marquee_label", data.marquee_label)}>
      <div className="marquee-track">
        <RepeatList
          mode={mode}
          tag="div"
          className="contents"
          alias="feature"
          collection="landing_features"
          items={data.landing_features.concat(data.landing_features)}
          placeholder={placeholderFeature}
        >
          {(feature) => <FeatureBlock mode={mode} feature={feature} />}
        </RepeatList>
      </div>
    </section>
  );
}

function FeatureBlock({ mode, feature }: { mode: Mode; feature: LandingFeature }) {
  return (
    <article
      box-="square"
      shear-="top"
      className="feature-block"
      data-feature-index={slot(mode, "feature.block", feature.id)}
      data-block={slot(mode, "feature.block", feature.id)}
    >
      <canvas className="grid-canvas" aria-hidden="true" />

      <div className="landing-header">
        <span is-="badge" variant-="foreground0" className="edge-badge">
          {slot(mode, "feature.badge", feature.badge)}
        </span>
      </div>

      <div className="landing-content" is-="typography-block">
        <h2 className="title-double">{slot(mode, "feature.title", feature.title)}</h2>

        <div is-="separator" className="accent-separator" />

        <p className="intro-prose">{slot(mode, "feature.desc", feature.desc)}</p>

        {mode === "template" ? (
          <>
            {when(mode, "feature.has_buttons")}
            <div className="block-actions">
              <RepeatList
                mode={mode}
                tag="span"
                className="contents"
                alias="btn"
                collection="feature.buttons"
                items={feature.buttons}
                placeholder={placeholderButton}
              >
                {(button) => (
                  <a className="block-btn" href={slot(mode, "btn.href", button.href)}>
                    {slot(mode, "btn.label", button.label)}
                  </a>
                )}
              </RepeatList>
            </div>
            {endWhen(mode)}
          </>
        ) : feature.buttons.length > 0 ? (
          <div className="block-actions">
            {feature.buttons.map((button) => (
              <a key={button.href} className="block-btn" href={button.href}>
                {button.label}
              </a>
            ))}
          </div>
        ) : null}
      </div>
    </article>
  );
}

const placeholderReadout = { before: "", label: "", feature: "0", is_first: false };

const placeholderFeature: LandingFeature = {
  id: "0",
  badge: "",
  title: "",
  desc: "",
  buttons: [{ label: "", href: "" }],
};

const placeholderButton = { label: "", href: "" };
