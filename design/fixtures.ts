// The data a page is designed against. Deliberately realistic: a Thai title beside an English one, a stage
// with no Thai title at all — the E6.1 falsification has to be visible in the gallery, not only in the test.
//
// i18n lives in the data supply: every fixture is a function of the locale, and a page asks for the
// fixture of the locale its request carries. The template port renders the Thai set, the served default,
// so the generated templates keep their slot expressions unchanged.
import { type Locale } from "./locale.tsx";

export interface StageFixture {
  id: string;
  title_en: string;
  title_th: string;
  difficulty_min: number;
  difficulty_max: number;
  tags: string[];
  /// How much of the stage a learner has done, and whether the bank offers a next task.
  done: number;
  total: number;
  has_next: boolean;
  next_id: string;
  next_title: string;
  is_finished: boolean;
  is_empty: boolean;
}

export interface TrackFixture {
  id: string;
  title_en: string;
  title_th: string;
  description_en: string;
  description_th: string;
  stages: StageFixture[];
}

export interface PageFixture {
  site_name: string;
  heading: string;
  lede: string;
  band_label: string;
  start_label: string;
  empty_label: string;
  done_label: string;
  next_label: string;
  finished_label: string;
  no_next_label: string;
  empty_stage_label: string;
  has_learner: boolean;
  tracks: TrackFixture[];
}

export interface TaskFixture {
  site_name: string;
  task_id: string;
  title: string;
  limit_label: string;
  limits_time_label: string;
  limits_memory_label: string;
  limits_reserved_label: string;
  used_memory_label: string;
  reserved_memory_label: string;
  time_ms: number;
  memory_used_mb: number;
  memory_reserved_mb: number;
  statement: string;
  example_label: string;
  sample_input_label: string;
  sample_output_label: string;
  sample_note: string;
  example_input: string;
  example_output: string;
  source_label: string;
  submit_label: string;
  submit_hint: string;
  starter_source: string;
  verdict_pending: string;
}

export const taskFixture: Record<Locale, TaskFixture> = {
  th: {
    site_name: "CMS Learn",
    task_id: "range-sum-query",
    title: "ผลรวมของช่วงข้อมูล",
    limit_label: "ขีดจำกัด",
    limits_time_label: "เวลา",
    limits_memory_label: "หน่วยความจำ",
    limits_reserved_label: "หน่วยความจำที่จอง",
    used_memory_label: "ใช้จริง",
    reserved_memory_label: "ที่จองไว้",
    time_ms: 1000,
    memory_used_mb: 256,
    memory_reserved_mb: 512,
    statement: "<p>ให้ลำดับตัวเลขและคำถามหลายข้อ จงตอบผลรวมของแต่ละช่วง</p>",
    example_label: "ตัวอย่าง",
    sample_input_label: "ข้อมูลเข้า",
    sample_output_label: "ข้อมูลออก",
    sample_note: "ไล่ตัวอย่างด้วยมือก่อนเขียนโค้ด",
    example_input: "3 2\n1 2 3\n1 2\n2 3\n",
    example_output: "3\n5\n",
    source_label: "โค้ดของคุณ",
    submit_label: "ส่งคำตอบ",
    submit_hint: "ส่งโค้ดนี้ ยังลอยอยู่แม้เลื่อนหน้า",
    starter_source: "#include <iostream>\nint main() { return 0; }\n",
    verdict_pending: "ยังไม่มีผลการตรวจ",
  },
  en: {
    site_name: "CMS Learn",
    task_id: "range-sum-query",
    title: "Range Sum Query",
    limit_label: "Limits",
    limits_time_label: "Time",
    limits_memory_label: "Memory",
    limits_reserved_label: "Reserved memory",
    used_memory_label: "used",
    reserved_memory_label: "reserved",
    time_ms: 1000,
    memory_used_mb: 256,
    memory_reserved_mb: 512,
    statement: "<p>You are given a sequence of numbers and several range questions. Answer the sum of each range.</p>",
    example_label: "Example",
    sample_input_label: "Input",
    sample_output_label: "Output",
    sample_note: "Trace the example by hand before writing code.",
    example_input: "3 2\n1 2 3\n1 2\n2 3\n",
    example_output: "3\n5\n",
    source_label: "Your code",
    submit_label: "Submit",
    submit_hint: "Submit this code; the button stays in place while the page scrolls",
    starter_source: "#include <iostream>\nint main() { return 0; }\n",
    verdict_pending: "No verdict yet",
  },
};

export const homeFixture: Record<Locale, PageFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "หลักสูตร",
    lede: "เลือกเส้นทางและเริ่มจากขั้นที่ตรงกับคุณ",
    band_label: "ระดับความยาก",
    start_label: "เริ่มขั้นนี้",
    empty_label: "ยังไม่มีหลักสูตร",
    done_label: "ทำแล้ว",
    next_label: "แบบฝึกหัดถัดไป",
    finished_label: "ขั้นนี้ทำครบแล้ว",
    no_next_label: "ยังไม่มีแบบฝึกหัดใหม่ในขั้นนี้ตอนนี้",
    empty_stage_label: "ขั้นนี้ยังไม่มีแบบฝึกหัด",
    has_learner: true,
    tracks: [
      {
        id: "t-usaco",
        title_en: "USACO ladder",
        title_th: "เส้นทางแบบ USACO",
        description_en: "Four divisions, the way USACO itself progresses.",
        description_th: "สี่ระดับตามแนวทางของ USACO",
        stages: [
          {
            id: "st-bronze",
            title_en: "Bronze",
            title_th: "ทองแดง",
            difficulty_min: 800,
            difficulty_max: 1200,
            tags: ["io", "complexity", "simulation"],
            done: 1,
            total: 3,
            has_next: true,
            next_id: "range-sum-query",
            next_title: "ผลรวมของช่วงข้อมูล",
            is_finished: false,
            is_empty: false,
          },
          {
            // No Thai title on purpose: the page must fall back to English rather than render an empty
            // heading, and the gallery shows whether it does.
            id: "st-silver",
            title_en: "Silver",
            title_th: "",
            difficulty_min: 1100,
            difficulty_max: 1500,
            tags: ["prefix-sums", "binary-search"],
            done: 2,
            total: 2,
            has_next: false,
            next_id: "",
            next_title: "",
            is_finished: true,
            is_empty: false,
          },
        ],
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "Curriculum",
    lede: "Pick a route and start from the stage that matches you.",
    band_label: "Difficulty",
    start_label: "Start this stage",
    empty_label: "No curriculum yet",
    done_label: "done",
    next_label: "Next task",
    finished_label: "This stage is finished",
    no_next_label: "No new task in this stage yet",
    empty_stage_label: "No task in this stage yet",
    has_learner: true,
    tracks: [
      {
        id: "t-usaco",
        title_en: "USACO ladder",
        title_th: "เส้นทางแบบ USACO",
        description_en: "Four divisions, the way USACO itself progresses.",
        description_th: "สี่ระดับตามแนวทางของ USACO",
        stages: [
          {
            id: "st-bronze",
            title_en: "Bronze",
            title_th: "ทองแดง",
            difficulty_min: 800,
            difficulty_max: 1200,
            tags: ["io", "complexity", "simulation"],
            done: 1,
            total: 3,
            has_next: true,
            next_id: "range-sum-query",
            next_title: "Range Sum Query",
            is_finished: false,
            is_empty: false,
          },
          {
            id: "st-silver",
            title_en: "Silver",
            title_th: "",
            difficulty_min: 1100,
            difficulty_max: 1500,
            tags: ["prefix-sums", "binary-search"],
            done: 2,
            total: 2,
            has_next: false,
            next_id: "",
            next_title: "",
            is_finished: true,
            is_empty: false,
          },
        ],
      },
    ],
  },
};

export interface DifficultySquare {
  id: string;
  is_filled: boolean;
}

/// One highlighted readout in the landing's prose: the words before it, the words in it, and the
/// feature block the engine seeks when it is clicked.
export interface ProseReadout {
  before: string;
  label: string;
  feature: string;
  is_first: boolean;
}

/// One button inside a landing feature block: where it leads, in the reader's language.
export interface FeatureButton {
  label: string;
  href: string;
}

/// One feature block of the landing marquee, as the AI-studio source declares it.
export interface LandingFeature {
  id: string;
  badge: string;
  title: string;
  desc: string;
  buttons: FeatureButton[];
}

/// The landing page: the hero's words, the prose that carries the readouts, and the marquee's blocks.
export interface LandingFixture {
  site_name: string;
  hero_badge: string;
  hero_title: string;
  marquee_label: string;
  prose_lead: string;
  prose_languages: string;
  prose_after_languages: string;
  prose_before_judge: string;
  prose_judge: string;
  prose_tail: string;
  judge_feature: number;
  prose_readouts: ProseReadout[];
  landing_features: LandingFeature[];
}

export const landingFixture: Record<Locale, LandingFixture> = {
  th: {
    site_name: "CMS Learn",
    hero_badge: "CMS-Learn",
    hero_title: "CMS Learn",
    marquee_label: "คุณสมบัติหลัก",
    prose_lead: "CMS Learn คือแพลตฟอร์มฝึกเขียนโปรแกรมแข่งขันใน",
    prose_languages: "ภาษาไทยและอังกฤษ",
    prose_after_languages: "สำหรับเดสก์ท็อปและมือถือ ปรับจังหวะการเรียนรู้ได้เองทั้ง",
    prose_before_judge: "พร้อม",
    prose_judge: "ผลตรวจทันใจ",
    prose_tail: "",
    judge_feature: 3,
    prose_readouts: [
      { before: "", label: "สาย USACO", feature: "0", is_first: true },
      { before: " และ", label: "สาย IOI", feature: "0", is_first: false },
      { before: " ค้นหาจาก", label: "คลังโจทย์", feature: "1", is_first: false },
      { before: " และสร้างโจทย์ใหม่", label: "ได้ทันที", feature: "2", is_first: false },
    ],
    landing_features: [
      {
        id: "0",
        badge: "สายฝึก",
        title: "สองสายฝึก",
        desc: "ปรับจังหวะการเรียนรู้ได้เองทั้งสาย USACO และสาย IOI ก้าวหน้าตามจังหวะที่เหมาะกับคุณ",
        buttons: [
          { label: "USACO", href: "/curriculum#t-usaco" },
          { label: "IOI", href: "/curriculum#t-ioi" },
        ],
      },
      {
        id: "1",
        badge: "คลังโจทย์",
        title: "คลังโจทย์",
        desc: "เลือกฝึกจากคลังโจทย์ร่วมกันครบทุกหัวข้อและระดับความยาก ทั้งภาษาไทยและอังกฤษ",
        buttons: [{ label: "เลือกดูโจทย์", href: "/tasks" }],
      },
      {
        id: "2",
        badge: "สร้างทันที",
        title: "สร้างทันที",
        desc: "สร้างโจทย์ฝึกซ้อมใหม่ได้ตลอดเวลาเมื่อต้องการโจทย์เพิ่ม พร้อมตรวจสอบก่อนเผยแพร่",
        buttons: [{ label: "สร้างโจทย์", href: "/tasks" }],
      },
      {
        id: "3",
        badge: "ตรวจผล",
        title: "ตรวจผลไว",
        desc: "ส่งโค้ดได้ทุกเวลาทั้งเดสก์ท็อปและมือถือ พร้อมผลการตรวจที่เที่ยงตรงในทุกครั้ง",
        buttons: [],
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    hero_badge: "CMS-Learn",
    hero_title: "CMS Learn",
    marquee_label: "Core Features",
    prose_lead: "CMS Learn is a competitive programming learning platform in ",
    prose_languages: "Thai and English",
    prose_after_languages: " for desktop and mobile. Tailor your own learning pace across the ",
    prose_before_judge: " with ",
    prose_judge: "instant judging",
    prose_tail: ".",
    judge_feature: 3,
    prose_readouts: [
      { before: "", label: "USACO ladder", feature: "0", is_first: true },
      { before: " and the ", label: "IOI path", feature: "0", is_first: false },
      { before: ", browse the ", label: "problem library", feature: "1", is_first: false },
      { before: ", and generate fresh problems ", label: "on-the-fly", feature: "2", is_first: false },
    ],
    landing_features: [
      {
        id: "0",
        badge: "TRACKS",
        title: "Two Tracks",
        desc: "Tailor your own learning pace across the USACO ladder and the IOI path as you progress.",
        buttons: [
          { label: "USACO", href: "/curriculum#t-usaco" },
          { label: "IOI", href: "/curriculum#t-ioi" },
        ],
      },
      {
        id: "1",
        badge: "LIBRARY",
        title: "Task Bank",
        desc: "Browse one shared problem library across topics and difficulty levels in Thai and English.",
        buttons: [{ label: "Browse Tasks", href: "/tasks" }],
      },
      {
        id: "2",
        badge: "ON-THE-FLY",
        title: "On-the-Fly",
        desc: "Generate fresh practice problems whenever you want more drills, verified before release.",
        buttons: [{ label: "Generate Tasks", href: "/tasks" }],
      },
      {
        id: "3",
        badge: "JUDGE",
        title: "Fast Judge",
        desc: "Run solutions anytime on desktop or mobile with reliable judging for every submission.",
        buttons: [],
      },
    ],
  },
};


export interface TopicTag {
  id: string;
  label: string;
}

/// A row of the all-tasks page: what the list shows, nothing it does not.
export interface TaskListRow {
  id: string;
  title: string;
  difficulty: number;
  difficulty_squares: DifficultySquare[];
  topics: TopicTag[];
  is_attempted: boolean;
  is_solved: boolean;
}

/// One entry of the topic vocabulary the filter offers.
export interface TopicChoice {
  id: string;
  label: string;
  is_chosen: boolean;
  href: string;
}

/// One rung as the page filter offers it: the same shape the shell's meter draws.
export interface LevelChoice {
  id: string;
  title: string;
  band: string;
  value: string;
  is_chosen: boolean;
}

export interface EmptySuggestion {
  id: string;
  label: string;
  href: string;
}

export interface PageLink {
  id: string;
  label: string;
  href: string;
  is_current: boolean;
}

/// The all-tasks page: two filters, the words they need, and the sentence an empty result shows.
export interface TaskListFixture {
  site_name: string;
  heading: string;
  lede: string;
  level_label: string;
  any_level_label: string;
  topics_label: string;
  apply_label: string;
  current_label: string;
  difficulty_label: string;
  solved_label: string;
  attempted_label: string;
  empty_label: string;
  has_suggestions: boolean;
  empty_suggestions: EmptySuggestion[];
  has_pager: boolean;
  pager_pages: PageLink[];
  pager_label: string;
  pager_previous_label: string;
  pager_previous_href: string;
  pager_next_label: string;
  pager_next_href: string;
  stage_note: string;
  topics_line: string;
  filter_level_name: string;
  topics: TopicChoice[];
  levels: LevelChoice[];
  tasks: TaskListRow[];
}

export const difficultySquares = (difficulty: number): DifficultySquare[] => {
  const filled = Math.min(5, Math.max(1, Math.round(((difficulty - 800) / 2700) * 4) + 1));
  return Array.from({ length: 5 }, (_, index) => ({
    id: String(index),
    is_filled: index < filled,
  }));
};

export const taskListFixture: Record<Locale, TaskListFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "แบบฝึกหัดทั้งหมด",
    lede: "กรองตามระดับและหัวข้อ เลือกได้หลายหัวข้อพร้อมกัน",
    level_label: "ระดับ",
    any_level_label: "ทุกระดับ",
    topics_label: "หัวข้อ",
    apply_label: "กรอง",
    current_label: "กำลังกรอง",
    difficulty_label: "ความยาก",
    solved_label: "ผ่านแล้ว",
    attempted_label: "กำลังทำ",
    empty_label: "ไม่มีแบบฝึกหัดที่ตรงกับตัวกรองนี้",
    has_suggestions: true,
    empty_suggestions: [
      { id: "drop-level", label: "ลองทุกระดับ", href: "/tasks?topic:complexity=on&topic:io=on" },
      { id: "drop-topics", label: "ลองทุกหัวข้อ", href: "/tasks?level=1500-1800" },
      { id: "drop-all", label: "ล้างตัวกรองทั้งหมด", href: "/tasks" },
    ],
    has_pager: true,
    pager_pages: [
      { id: "1", label: "1", href: "/tasks?page=1", is_current: false },
      { id: "2", label: "2", href: "/tasks?page=2", is_current: true },
      { id: "3", label: "3", href: "/tasks?page=3", is_current: false },
    ],
    pager_label: "การแบ่งหน้า",
    pager_previous_label: "ก่อนหน้า",
    pager_previous_href: "/tasks?page=1",
    pager_next_label: "ถัดไป",
    pager_next_href: "/tasks?page=3",
    stage_note: "ขั้น: ทองแดง",
    topics_line: "io, complexity",
    filter_level_name: "ค่าย 1",
    levels: [
      { id: "toi-zero", title: "TOI-Zero", band: "800–1400", value: "800-1400", is_chosen: false },
      { id: "camp-1", title: "Camp 1", band: "1500–1800", value: "1500-1800", is_chosen: true },
      { id: "camp-2", title: "Camp 2", band: "1900–2400", value: "1900-2400", is_chosen: false },
      { id: "toi-ioi", title: "TOI-IOI", band: "2500–3500", value: "2500-3500", is_chosen: false },
    ],
    topics: [
      { id: "complexity", label: "ความซับซ้อนของเวลาและหน่วยความจำ", is_chosen: true, href: "/tasks?topic:io=on&level=1500-1800" },
      { id: "io", label: "การรับส่งข้อมูล", is_chosen: true, href: "/tasks?topic:complexity=on&level=1500-1800" },
      { id: "simulation", label: "การจำลอง", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:simulation=on&level=1500-1800" },
      { id: "sorting", label: "การเรียงลำดับ", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:sorting=on&level=1500-1800" },
      { id: "binary-search", label: "การค้นหาแบบทวิภาค", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:binary-search=on&level=1500-1800" },
      { id: "prefix-sums", label: "ผลรวมสะสม", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:prefix-sums=on&level=1500-1800" },
      { id: "two-pointers", label: "สองตัวชี้", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:two-pointers=on&level=1500-1800" },
      { id: "greedy", label: "การเลือกแบบละโมบ", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:greedy=on&level=1500-1800" },
      { id: "dp", label: "การโปรแกรมพลวัต", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:dp=on&level=1500-1800" },
      { id: "bfs", label: "การค้นหาแบบกว้าง", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:bfs=on&level=1500-1800" },
      { id: "dfs", label: "การค้นหาแบบลึก", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:dfs=on&level=1500-1800" },
    ],
    tasks: [
      {
        id: "range-sum-query",
        title: "ผลรวมของช่วงข้อมูล",
        difficulty: 900,
        difficulty_squares: difficultySquares(900),
        topics: [
          { id: "io", label: "การรับเข้าและส่งออก" },
          { id: "complexity", label: "ความซับซ้อน" },
        ],
        is_attempted: false,
        is_solved: true,
      },
      {
        id: "two-numbers",
        title: "ผลรวมสองจำนวน",
        difficulty: 800,
        difficulty_squares: difficultySquares(800),
        topics: [{ id: "io", label: "การรับเข้าและส่งออก" }],
        is_attempted: true,
        is_solved: false,
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "All tasks",
    lede: "Filter by level and topic; several topics may be chosen at once.",
    level_label: "Level",
    any_level_label: "All levels",
    topics_label: "Topics",
    apply_label: "Filter",
    current_label: "Filtering",
    difficulty_label: "Difficulty",
    solved_label: "solved",
    attempted_label: "attempted",
    empty_label: "No task matches this filter",
    has_suggestions: true,
    empty_suggestions: [
      { id: "drop-level", label: "Try every level", href: "/tasks?topic:complexity=on&topic:io=on" },
      { id: "drop-topics", label: "Try every topic", href: "/tasks?level=1500-1800" },
      { id: "drop-all", label: "Clear every filter", href: "/tasks" },
    ],
    has_pager: true,
    pager_pages: [
      { id: "1", label: "1", href: "/tasks?page=1", is_current: false },
      { id: "2", label: "2", href: "/tasks?page=2", is_current: true },
      { id: "3", label: "3", href: "/tasks?page=3", is_current: false },
    ],
    pager_label: "Pages",
    pager_previous_label: "Previous",
    pager_previous_href: "/tasks?page=1",
    pager_next_label: "Next",
    pager_next_href: "/tasks?page=3",
    stage_note: "Stage: Bronze",
    topics_line: "io, complexity",
    filter_level_name: "Camp 1",
    levels: [
      { id: "toi-zero", title: "TOI-Zero", band: "800–1400", value: "800-1400", is_chosen: false },
      { id: "camp-1", title: "Camp 1", band: "1500–1800", value: "1500-1800", is_chosen: true },
      { id: "camp-2", title: "Camp 2", band: "1900–2400", value: "1900-2400", is_chosen: false },
      { id: "toi-ioi", title: "TOI-IOI", band: "2500–3500", value: "2500-3500", is_chosen: false },
    ],
    topics: [
      { id: "complexity", label: "Time & memory complexity", is_chosen: true, href: "/tasks?topic:io=on&level=1500-1800" },
      { id: "io", label: "Input / output", is_chosen: true, href: "/tasks?topic:complexity=on&level=1500-1800" },
      { id: "simulation", label: "Simulation", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:simulation=on&level=1500-1800" },
      { id: "sorting", label: "Sorting", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:sorting=on&level=1500-1800" },
      { id: "binary-search", label: "Binary search", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:binary-search=on&level=1500-1800" },
      { id: "prefix-sums", label: "Prefix sums", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:prefix-sums=on&level=1500-1800" },
      { id: "two-pointers", label: "Two pointers", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:two-pointers=on&level=1500-1800" },
      { id: "greedy", label: "Greedy", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:greedy=on&level=1500-1800" },
      { id: "dp", label: "Dynamic programming", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:dp=on&level=1500-1800" },
      { id: "bfs", label: "Breadth-first search", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:bfs=on&level=1500-1800" },
      { id: "dfs", label: "Depth-first search", is_chosen: false, href: "/tasks?topic:complexity=on&topic:io=on&topic:dfs=on&level=1500-1800" },
    ],
    tasks: [
      {
        id: "range-sum-query",
        title: "Range Sum Query",
        difficulty: 900,
        difficulty_squares: difficultySquares(900),
        topics: [
          { id: "io", label: "Input and output" },
          { id: "complexity", label: "Complexity" },
        ],
        is_attempted: false,
        is_solved: true,
      },
      {
        id: "two-numbers",
        title: "Two Numbers",
        difficulty: 800,
        difficulty_squares: difficultySquares(800),
        topics: [{ id: "io", label: "Input and output" }],
        is_attempted: true,
        is_solved: false,
      },
    ],
  },
};

export interface SigninFixture {
  site_name: string;
  title: string;
  lede: string;
  email_label: string;
  email_placeholder: string;
  password_label: string;
  submit_label: string;
  signup_label: string;
  /// The canned message a failed attempt or a completed verification shows; empty on a first visit.
  message: string;
}

export interface SignupFixture {
  site_name: string;
  title: string;
  lede: string;
  email_label: string;
  email_placeholder: string;
  handle_label: string;
  organisation_label: string;
  no_organisation_label: string;
  password_label: string;
  submit_label: string;
  signin_label: string;
  message: string;
}

export const signinFixture: Record<Locale, SigninFixture> = {
  th: {
    site_name: "CMS Learn",
    title: "เข้าสู่ระบบ",
    lede: "ใช้บัญชีที่ยืนยันอีเมลแล้วเพื่อเข้าสู่ระบบ",
    email_label: "อีเมล",
    email_placeholder: "you@example.com",
    password_label: "รหัสผ่าน",
    submit_label: "เข้าสู่ระบบ",
    signup_label: "ยังไม่มีบัญชี? สมัครสมาชิก",
    message: "",
  },
  en: {
    site_name: "CMS Learn",
    title: "Sign in",
    lede: "Use an account whose email is verified to sign in.",
    email_label: "Email",
    email_placeholder: "you@example.com",
    password_label: "Password",
    submit_label: "Sign in",
    signup_label: "No account yet? Sign up",
    message: "",
  },
};

export const signupFixture: Record<Locale, SignupFixture> = {
  th: {
    site_name: "CMS Learn",
    title: "สมัครสมาชิก",
    lede: "สร้างบัญชี แล้วยืนยันอีเมลของคุณก่อนเข้าสู่ระบบ",
    email_label: "อีเมล",
    email_placeholder: "you@example.com",
    handle_label: "ชื่อผู้ใช้",
    organisation_label: "โรงเรียน",
    no_organisation_label: "ไม่ใช่โรงเรียนในรายการ",
    password_label: "รหัสผ่าน",
    submit_label: "สมัครสมาชิก",
    signin_label: "มีบัญชีอยู่แล้ว? เข้าสู่ระบบ",
    message: "",
  },
  en: {
    site_name: "CMS Learn",
    title: "Sign up",
    lede: "Create an account and verify your email before signing in.",
    email_label: "Email",
    email_placeholder: "you@example.com",
    handle_label: "Username",
    organisation_label: "School",
    no_organisation_label: "None of these",
    password_label: "Password",
    submit_label: "Sign up",
    signin_label: "Already have an account? Sign in",
    message: "",
  },
};

export interface SignupRetentionFixture {
  notice: string;
  href: string;
  link_label: string;
}

export const signupRetentionFixture: Record<Locale, SignupRetentionFixture> = {
  th: {
    notice: "ข้อมูลของผู้เรียนจะถูกเก็บไว้ตราบเท่าที่บัญชียังอยู่ ลบเมื่อบัญชีถูกลบ และขอลบได้ทุกเมื่อ",
    href: "/policy",
    link_label: "นโยบายความเป็นส่วนตัว",
  },
  en: {
    notice:
      "A learner's data is kept while the account exists, deleted with it, and a request to remove it may be made at any time.",
    href: "/policy",
    link_label: "Privacy policy",
  },
};

/// A row of the administrator panel's roster.
export interface LearnerRow {
  id: string;
  handle: string;
  status: string;
  level: string;
}

/// The administrator panel's page data. Every field names a template variable the server fills.
/// One model record as the page lists it: the address and protocol the worker calls, and the two flags the
/// operator switches.
export interface ModelRow {
  name: string;
  base_url: string;
  protocol: string;
  model_id: string;
  is_default: boolean;
  enabled: boolean;
}

/// The model records page: the words around the table and the add form, plus one record of each state.
export interface ModelsFixture {
  site_name: string;
  title: string;
  lede: string;
  notice: string;
  has_notice: boolean;
  list_title: string;
  name_label: string;
  address_label: string;
  protocol_label: string;
  model_label: string;
  state_label: string;
  enabled_label: string;
  disabled_label: string;
  default_label: string;
  enable_label: string;
  disable_label: string;
  pick_label: string;
  add_title: string;
  key_label: string;
  key_hint: string;
  make_default_label: string;
  add_label: string;
  empty_label: string;
  action: string;
  csrf_token: string;
  has_no_models: boolean;
  protocols: string[];
  models: ModelRow[];
}

export const modelsFixture: Record<Locale, ModelsFixture> = {
  th: {
    site_name: "CMS Learn",
    title: "โมเดล",
    lede: "โมเดลที่ worker เรียกใช้: มีหนึ่งรายการเป็นค่าเริ่มต้นที่เปิดใช้งาน",
    notice: "",
    has_notice: false,
    list_title: "รายการ",
    name_label: "ชื่อ",
    address_label: "ที่อยู่",
    protocol_label: "โปรโตคอล",
    model_label: "รหัสโมเดล",
    state_label: "สถานะ",
    enabled_label: "เปิดใช้งาน",
    disabled_label: "ปิดใช้งาน",
    default_label: "ค่าเริ่มต้น",
    enable_label: "เปิดใช้งาน",
    disable_label: "ปิดใช้งาน",
    pick_label: "ตั้งเป็นค่าเริ่มต้น",
    add_title: "เพิ่มโมเดล",
    key_label: "กุญแจ",
    key_hint: "เก็บแบบปิดผนึก; จะไม่แสดงอีก",
    make_default_label: "ตั้งเป็นค่าเริ่มต้น",
    add_label: "เพิ่มรายการ",
    empty_label: "ยังไม่มีรายการโมเดล: worker จะปฏิเสธจนกว่าจะมี",
    action: "/admin/models",
    csrf_token: "0f8c1a5e7b9d4c2a",
    has_no_models: false,
    protocols: ["openai-chat"],
    models: [
      {
        name: "primary",
        base_url: "https://api.example.com/v1",
        protocol: "openai-chat",
        model_id: "gpt-5.1",
        is_default: true,
        enabled: true,
      },
      {
        name: "spare",
        base_url: "https://backup.example.com/v1",
        protocol: "openai-chat",
        model_id: "gpt-5.1-mini",
        is_default: false,
        enabled: false,
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    title: "Models",
    lede: "The model the worker calls: one record is the enabled default.",
    notice: "",
    has_notice: false,
    list_title: "Records",
    name_label: "Name",
    address_label: "Base address",
    protocol_label: "Protocol",
    model_label: "Model id",
    state_label: "State",
    enabled_label: "enabled",
    disabled_label: "disabled",
    default_label: "default",
    enable_label: "Enable",
    disable_label: "Disable",
    pick_label: "Make default",
    add_title: "Add a model",
    key_label: "Key",
    key_hint: "Stored sealed; it is never shown again.",
    make_default_label: "Make it the default",
    add_label: "Add record",
    empty_label: "No model record yet: the worker refuses until one exists.",
    action: "/admin/models",
    csrf_token: "0f8c1a5e7b9d4c2a",
    has_no_models: false,
    protocols: ["openai-chat"],
    models: [
      {
        name: "primary",
        base_url: "https://api.example.com/v1",
        protocol: "openai-chat",
        model_id: "gpt-5.1",
        is_default: true,
        enabled: true,
      },
      {
        name: "spare",
        base_url: "https://backup.example.com/v1",
        protocol: "openai-chat",
        model_id: "gpt-5.1-mini",
        is_default: false,
        enabled: false,
      },
    ],
  },
};

export interface AdminFixture {
  site_name: string;
  title: string;
  lede: string;
  admin_handle: string;
  csrf_token: string;
  notice: string;
  message: string;
  roster_label: string;
  empty_label: string;
  id_label: string;
  handle_label: string;
  status_label: string;
  level_label: string;
  email_label: string;
  password_label: string;
  role_label: string;
  learner_id_label: string;
  admin_id_label: string;
  create_learner_label: string;
  create_admin_label: string;
  approve_label: string;
  revoke_admin_label: string;
  close_account_label: string;
  close_account_lede: string;
  close_account_submit_label: string;
  issue_verification_label: string;
  publish_task_label: string;
  approve_task_label: string;
  comparisons_link_label: string;
  generate_link_label: string;
  models_link_label: string;
  orgs_link_label: string;
  task_id_label: string;
  task_version_label: string;
  job_id_label: string;
  grant_role_label: string;
  role_name_label: string;
  roles: RoleFixture[];
  administrators: AdminFixtureRow[];
  submit_label: string;
  learners: LearnerRow[];
}

/// One role the grant form can name, and one administrator it can name.
export interface RoleFixture {
  id: string;
  name: string;
}

export interface AdminFixtureRow {
  id: string;
  handle: string;
}

export const adminFixture: Record<Locale, AdminFixture> = {
  th: {
    site_name: "CMS Learn",
    title: "ผู้ดูแลระบบ",
    lede: "ลงชื่อเข้าใช้ในชื่อ",
    admin_handle: "operator",
    csrf_token: "0f8c1a5e7b9d4c2a",
    notice: "สร้างบัญชีผู้เรียนแล้ว",
    message: "",
    roster_label: "บัญชีผู้เรียน",
    empty_label: "ยังไม่มีผู้เรียน",
    id_label: "รหัสบัญชี",
    handle_label: "ชื่อบัญชี",
    status_label: "สถานะ",
    level_label: "ระดับ",
    email_label: "อีเมล",
    password_label: "รหัสผ่าน",
    role_label: "บทบาท",
    learner_id_label: "รหัสผู้เรียน",
    admin_id_label: "รหัสผู้ดูแล",
    create_learner_label: "สร้างบัญชีผู้เรียน",
    create_admin_label: "สร้างบัญชีผู้ดูแล",
    approve_label: "อนุมัติผู้เรียน",
    revoke_admin_label: "เพิกถอนผู้ดูแล",
    close_account_label: "ปิดบัญชีผู้เรียน",
    close_account_lede: "การปิดบัญชีจะลบชื่อผู้ใช้ อีเมล รหัสผ่าน และระดับออกถาวร แต่คงรายการส่งคำตอบไว้เป็นหลักฐาน",
    close_account_submit_label: "ปิดบัญชีถาวร",
    issue_verification_label: "ออกรหัสยืนยัน",
    publish_task_label: "เผยแพร่โจทย์",
    approve_task_label: "อนุมัติโจทย์ที่สร้าง",
    comparisons_link_label: "ตรวจความคล้าย",
    generate_link_label: "สร้างโจทย์",
    models_link_label: "โมเดล",
    orgs_link_label: "โรงเรียน",
    task_id_label: "รหัสโจทย์",
    task_version_label: "เวอร์ชัน",
    job_id_label: "รหัสงาน",
    grant_role_label: "ให้บทบาท",
    role_name_label: "ชื่อบทบาท",
    roles: [
      { id: "6f1c2a94-0b7e-4c53-9a1d-2e8f7b6c5d40", name: "operator" },
      { id: "7a2d3b05-1c8f-4d64-ab2e-3f9a8c7d6e51", name: "author" },
    ],
    administrators: [
      { id: "9b3e4c16-2d9a-4e75-bc3f-4a0b9d8e7f62", handle: "operator" },
    ],
    submit_label: "บันทึก",
    learners: [
      { id: "8f14e45f-ceea-467a-9c1e-0f5a2b3c4d5e", handle: "student_one", status: "active", level: "camp-1" },
      { id: "c9f0f895-fb98-4c4b-8b0d-1a2b3c4d5e6f", handle: "student_two", status: "pending", level: "" },
    ],
  },
  en: {
    site_name: "CMS Learn",
    title: "Administrators",
    lede: "Signed in as",
    admin_handle: "operator",
    csrf_token: "0f8c1a5e7b9d4c2a",
    notice: "Learner account created",
    message: "",
    roster_label: "Learner accounts",
    empty_label: "No learner yet",
    id_label: "Account id",
    handle_label: "Handle",
    status_label: "Status",
    level_label: "Level",
    email_label: "Email",
    password_label: "Password",
    role_label: "Role",
    learner_id_label: "Learner id",
    admin_id_label: "Administrator id",
    create_learner_label: "Create a learner account",
    create_admin_label: "Create an administrator account",
    approve_label: "Approve a learner",
    revoke_admin_label: "Revoke an administrator",
    close_account_label: "Close a learner account",
    close_account_lede: "Closing removes the handle, email, password, and level permanently. Submissions stay attached as the record.",
    close_account_submit_label: "Close account",
    issue_verification_label: "Issue a verification code",
    publish_task_label: "Publish a task",
    approve_task_label: "Approve a generated task",
    comparisons_link_label: "Comparisons",
    generate_link_label: "Generate",
    models_link_label: "Models",
    orgs_link_label: "Schools",
    task_id_label: "Task id",
    task_version_label: "Version",
    job_id_label: "Job id",
    grant_role_label: "Grant a role",
    role_name_label: "Role name",
    roles: [
      { id: "6f1c2a94-0b7e-4c53-9a1d-2e8f7b6c5d40", name: "operator" },
      { id: "7a2d3b05-1c8f-4d64-ab2e-3f9a8c7d6e51", name: "author" },
    ],
    administrators: [
      { id: "9b3e4c16-2d9a-4e75-bc3f-4a0b9d8e7f62", handle: "operator" },
    ],
    submit_label: "Save",
    learners: [
      { id: "8f14e45f-ceea-467a-9c1e-0f5a2b3c4d5e", handle: "student_one", status: "active", level: "camp-1" },
      { id: "c9f0f895-fb98-4c4b-8b0d-1a2b3c4d5e6f", handle: "student_two", status: "pending", level: "" },
    ],
  },
};

/// One generation job as the page lists it: where the work stopped, never an invented progress number.
export interface GenerationJobRow {
  id: string;
  task_id: string;
  state: string;
  refusal: string;
  has_refusal: boolean;
  steps_line: string;
  steps_done: string;
}

export interface GenerateFixture {
  site_name: string;
  heading: string;
  lede: string;
  new_heading: string;
  task_id_label: string;
  task_version_label: string;
  brief_label: string;
  submit_label: string;
  jobs_heading: string;
  empty_label: string;
  refusal_label: string;
  has_jobs: boolean;
  has_live: boolean;
  live_stream: string;
  live_hint: string;
  csrf_token: string;
  action: string;
  jobs: GenerationJobRow[];
}

export const generateFixture: Record<Locale, GenerateFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "สร้างโจทย์",
    lede: "งานที่สั่งไว้ และขั้นตอนที่เดินไปแล้ว อ่านจากการบันทึกของแต่ละขั้น ไม่ใช่จากการประมาณ",
    new_heading: "สั่งสร้างงานใหม่",
    task_id_label: "รหัสโจทย์",
    task_version_label: "เวอร์ชัน",
    brief_label: "สิ่งที่ต้องการ",
    submit_label: "สั่งสร้าง",
    jobs_heading: "งานที่สั่งไว้",
    empty_label: "ยังไม่มีงาน",
    refusal_label: "เหตุผลที่หยุด",
    has_jobs: true,
    has_live: true,
    live_stream: "/admin/generate/12/stream",
    live_hint: "กำลังอ่านความคืบหน้าของงานล่าสุด",
    csrf_token: "csrf",
    action: "/admin/generate",
    jobs: [
      {
        id: "12",
        task_id: "sum-of-values",
        state: "running",
        refusal: "",
        has_refusal: false,
        steps_line: "1 2 3 · 5 6 7",
        steps_done: "3/7",
      },
      {
        id: "11",
        task_id: "graph-walk",
        state: "failed",
        refusal: "step 5: the reference was wrong on the smallest case",
        has_refusal: true,
        steps_line: "1 2 3 4 5 6 7",
        steps_done: "4/7",
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "Generate a task",
    lede: "Ordered jobs and the steps they walked, read from each step's record, not from an estimate.",
    new_heading: "Order a new job",
    task_id_label: "Task id",
    task_version_label: "Version",
    brief_label: "Brief",
    submit_label: "Order the job",
    jobs_heading: "Ordered jobs",
    empty_label: "No job yet",
    refusal_label: "Why it stopped",
    has_jobs: true,
    has_live: true,
    live_stream: "/admin/generate/12/stream",
    live_hint: "Reading the latest job's progress",
    csrf_token: "csrf",
    action: "/admin/generate",
    jobs: [
      {
        id: "12",
        task_id: "sum-of-values",
        state: "running",
        refusal: "",
        has_refusal: false,
        steps_line: "1 2 3 · 5 6 7",
        steps_done: "3/7",
      },
      {
        id: "11",
        task_id: "graph-walk",
        state: "failed",
        refusal: "step 5: the reference was wrong on the smallest case",
        has_refusal: true,
        steps_line: "1 2 3 4 5 6 7",
        steps_done: "4/7",
      },
    ],
  },
};
