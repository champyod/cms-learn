import { endWhen, otherwise, slot, when, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

// The learner's own record: what they touched, what passed, and nothing that the schema cannot support.
//
// A topic with no rows is "untried", never "weak": no column, no threshold and no ranking exists for the
// latter, so the page says that in words rather than inventing a judgement it would have to defend.

export interface TopicProgressRow {
  id: string;
  label: string;
  attempted: number;
  solved: number;
  is_untried: boolean;
}

export interface ProgressFixture {
  site_name: string;
  heading: string;
  lede: string;
  attempted_label: string;
  solved_label: string;
  untried_label: string;
  topic_heading: string;
  no_threshold: string;
  empty_label: string;
  latest_label: string;
  attempted: number;
  solved: number;
  last_attempted_on: string;
  last_solved_on: string;
  has_activity: boolean;
  has_topics: boolean;
  topics: TopicProgressRow[];
}

export const progressFixture: Record<Locale, ProgressFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ความคืบหน้า",
    lede: "ทุกตัวเลขในหน้านี้มาจากแถวที่บันทึกไว้จริง",
    attempted_label: "กำลังทำ",
    solved_label: "ผ่านแล้ว",
    untried_label: "ยังไม่เคยลอง",
    topic_heading: "หัวข้อ",
    no_threshold:
      "หัวข้อที่ยังไม่เคยลองไม่ใช่หัวข้อที่อ่อนแอ เพราะยังไม่มีเกณฑ์ใดในระบบที่ตัดสินว่าอ่อนหรือแข็ง",
    empty_label: "ยังไม่มีการส่งใด ๆ",
    latest_label: "ล่าสุด",
    attempted: 2,
    solved: 1,
    last_attempted_on: "2026-11-10",
    last_solved_on: "2026-11-09",
    has_activity: true,
    has_topics: true,
    topics: [
      { id: "dp", label: "กำหนดการพลวัต", attempted: 1, solved: 1, is_untried: false },
      { id: "sorting", label: "การเรียงลำดับ", attempted: 1, solved: 0, is_untried: false },
      { id: "io", label: "การรับเข้าและส่งออก", attempted: 0, solved: 0, is_untried: true },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "Progress",
    lede: "Every number on this page comes from a recorded row.",
    attempted_label: "Attempted",
    solved_label: "Solved",
    untried_label: "never tried",
    topic_heading: "Topic",
    no_threshold:
      "A topic never tried is not a weak topic: no criterion in the system judges weak or strong.",
    empty_label: "No submission yet",
    latest_label: "latest",
    attempted: 2,
    solved: 1,
    last_attempted_on: "2026-11-10",
    last_solved_on: "2026-11-09",
    has_activity: true,
    has_topics: true,
    topics: [
      { id: "dp", label: "Dynamic programming", attempted: 1, solved: 1, is_untried: false },
      { id: "sorting", label: "Sorting", attempted: 1, solved: 0, is_untried: false },
      { id: "io", label: "Input and output", attempted: 0, solved: 0, is_untried: true },
    ],
  },
};

const placeholderTopic: TopicProgressRow = {
  id: "t",
  label: "",
  attempted: 0,
  solved: 0,
  is_untried: false,
};

export function Progress({ mode, data }: { mode: Mode; data: ProgressFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="page-shell">
          <Body mode={mode} data={data} />
        </div>
      }
    />
  );
}

function Body({ mode, data }: { mode: Mode; data: ProgressFixture }) {
  return (
    <>
      <div className="page-head">
        <h1>{slot(mode, "heading", data.heading)}</h1>
        <p>{slot(mode, "lede", data.lede)}</p>
      </div>

      {mode === "template" ? (
        <>
          {when(mode, "has_activity")}
          <dl className="kpi-strip m-0">
            <div className="kpi-cell">
              <dt>{slot(mode, "attempted_label", data.attempted_label)}</dt>
              <dd>{slot(mode, "attempted", String(data.attempted))}</dd>
            </div>
            <div className="kpi-cell">
              <dt>{slot(mode, "solved_label", data.solved_label)}</dt>
              <dd>{slot(mode, "solved", String(data.solved))}</dd>
            </div>
            <div className="kpi-cell is-date">
              <dt>{slot(mode, "latest_label", data.latest_label)}</dt>
              <dd>{slot(mode, "last_attempted_on", data.last_attempted_on)}</dd>
            </div>
            <div className="kpi-cell is-date">
              <dt>
                {slot(mode, "solved_label", data.solved_label)}{" "}
                {slot(mode, "latest_label", data.latest_label)}
              </dt>
              <dd>{slot(mode, "last_solved_on", data.last_solved_on)}</dd>
            </div>
          </dl>
          {otherwise(mode)}
          <p className="mt-6 opacity-70">{slot(mode, "empty_label", data.empty_label)}</p>
          {endWhen(mode)}
        </>
      ) : data.has_activity ? (
        <dl className="kpi-strip m-0">
          <div className="kpi-cell">
            <dt>{slot(mode, "attempted_label", data.attempted_label)}</dt>
            <dd>{slot(mode, "attempted", String(data.attempted))}</dd>
          </div>
          <div className="kpi-cell">
            <dt>{slot(mode, "solved_label", data.solved_label)}</dt>
            <dd>{slot(mode, "solved", String(data.solved))}</dd>
          </div>
          <div className="kpi-cell is-date">
            <dt>{slot(mode, "latest_label", data.latest_label)}</dt>
            <dd>{slot(mode, "last_attempted_on", data.last_attempted_on)}</dd>
          </div>
          <div className="kpi-cell is-date">
            <dt>
              {slot(mode, "solved_label", data.solved_label)}{" "}
              {slot(mode, "latest_label", data.latest_label)}
            </dt>
            <dd>{slot(mode, "last_solved_on", data.last_solved_on)}</dd>
          </div>
        </dl>
      ) : (
        <p className="mt-6 opacity-70">{slot(mode, "empty_label", data.empty_label)}</p>
      )}

      {mode === "template" ? (
        <>
          {when(mode, "has_topics")}
          <div className="mt-8">
            <FluidBox label={slot(mode, "topic_heading", data.topic_heading)}>
              <table className="data-table">
                <thead>
                  <tr>
                    <th>{slot(mode, "topic_heading", data.topic_heading)}</th>
                    <th className="num">{slot(mode, "attempted_label", data.attempted_label)}</th>
                    <th className="num">{slot(mode, "solved_label", data.solved_label)}</th>
                  </tr>
                </thead>
                <RepeatList
                  mode={mode}
                  tag="tbody"
                  alias="topic"
                  collection="topics"
                  items={data.topics}
                  placeholder={placeholderTopic}
                >
                  {(topic) => (
                    <tr>
                      <td>{slot(mode, "topic.label", topic.label)}</td>
                      <td className="num">{slot(mode, "topic.attempted", String(topic.attempted))}</td>
                      <td className="num">
                        {when(mode, "topic.is_untried")}
                        <span className="tag-chip">
                          {slot(mode, "untried_label", data.untried_label)}
                        </span>
                        {otherwise(mode)}
                        {slot(mode, "topic.solved", String(topic.solved))}
                        {endWhen(mode)}
                      </td>
                    </tr>
                  )}
                </RepeatList>
              </table>
            </FluidBox>
          </div>
          {endWhen(mode)}
        </>
      ) : data.has_topics ? (
        <div className="mt-8">
          <FluidBox label={slot(mode, "topic_heading", data.topic_heading)}>
            <table className="data-table">
              <thead>
                <tr>
                  <th>{slot(mode, "topic_heading", data.topic_heading)}</th>
                  <th className="num">{slot(mode, "attempted_label", data.attempted_label)}</th>
                  <th className="num">{slot(mode, "solved_label", data.solved_label)}</th>
                </tr>
              </thead>
              <RepeatList
                mode={mode}
                tag="tbody"
                alias="topic"
                collection="topics"
                items={data.topics}
                placeholder={placeholderTopic}
              >
                {(topic) => (
                  <tr>
                    <td>{slot(mode, "topic.label", topic.label)}</td>
                    <td className="num">{slot(mode, "topic.attempted", String(topic.attempted))}</td>
                    <td className="num">
                      {topic.is_untried ? (
                        <span className="tag-chip">
                          {slot(mode, "untried_label", data.untried_label)}
                        </span>
                      ) : (
                        slot(mode, "topic.solved", String(topic.solved))
                      )}
                    </td>
                  </tr>
                )}
              </RepeatList>
            </table>
          </FluidBox>
        </div>
      ) : null}

      <p className="status-strip">{slot(mode, "no_threshold", data.no_threshold)}</p>
    </>
  );
}
