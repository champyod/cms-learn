// Copy, in two languages, typed so a missing translation is a compile error.
//
// Every visible string on the task view and the code-entry screen comes from here. The rule is not
// stylistic: Thai copy is the primary text for this school, and a hardcoded English label beside a
// dictionary-driven one is how a surface ends up half-translated in exactly the places nobody looks
// (labels, empty states, refusals). `Copy` is derived from the Thai object, so adding a key to one
// locale and forgetting the other fails `tsc` instead of rendering `undefined`.
import type { Locale, TaskStatus } from "./bank";

const th = {
  brand: "cms-learn",
  langTh: "TH",
  langEn: "EN",
  taskCrumb: "โจทย์",
  taskFacts: "ข้อมูลโจทย์",
  limits: "ข้อจำกัด",
  timeLimit: "เวลา",
  memoryLimit: "หน่วยความจำ",
  difficulty: "ระดับความยาก",
  topics: "หัวข้อ",
  origin: "ที่มา",
  originOriginal: "เขียนใหม่",
  originImported: "นำเข้า",
  originAi: "สร้างด้วย AI",
  checker: "ตัวตรวจคำตอบ",
  checkerStandard: "มาตรฐาน",
  checkerToken: "เทียบทีละคำ",
  checkerTestlib: "testlib",
  checkerInteractive: "โต้ตอบ",
  statusDraft: "ฉบับร่าง",
  statusVerified: "ตรวจสอบแล้ว",
  statusPublished: "เผยแพร่",
  statusRejected: "ตีกลับ",
  draftBanner: "โจทย์นี้ยังไม่ผ่านการตรวจสอบ — ยังไม่ใช่เนื้อหาสำหรับนักเรียน",
  rejectedBanner: "โจทย์นี้ถูกตีกลับ — ห้ามใช้สอนจนกว่าจะแก้ไข",
  samples: "ตัวอย่าง",
  sampleN: "ตัวอย่างที่ {n}",
  sampleInput: "ข้อมูลเข้า",
  sampleOutput: "ผลลัพธ์",
  openSubmit: "เขียนโค้ดส่ง →",
  backToTask: "← กลับไปที่โจทย์",
  submitTitle: "ส่งโค้ด",
  submitIntro: "เขียนโค้ดในช่องด้านล่าง หรืออัปโหลดไฟล์ .cpp .rs .py",
  languageLabel: "ภาษา",
  languageCpp: "C++",
  languageRust: "Rust",
  languagePython: "Python",
  sourceLabel: "โค้ดของคุณ",
  sourcePlaceholder: "// พิมพ์โค้ดที่นี่",
  uploadLabel: "หรืออัปโหลดไฟล์",
  uploadHint: "รับเฉพาะ .cpp .rs .py และไม่เกิน {kb} KB",
  fileLoaded: "โหลดแล้ว: {name}",
  clearSource: "ล้าง",
  submitButton: "ส่งคำตอบ",
  noticeHeading: "ยังส่งไม่ได้",
  noticeJudge: "ระบบตรวจคำตอบ (judge) ยังไม่ได้ติดตั้ง — ข้อ 003.4 รอเครื่องแม่ข่ายอยู่ จึงยังไม่มีการตัดสินใด ๆ ทั้งสิ้น",
  noticeUnverified: "โจทย์นี้ยังไม่ผ่านการตรวจสอบ จึงยังเปิดรับคำตอบไม่ได้",
  refusalEmpty: "ยังไม่มีโค้ด — พิมพ์หรืออัปโหลดก่อน",
  refusalTooLarge: "ไฟล์ใหญ่เกิน {kb} KB",
  refusalBadExtension: "นามสกุลไฟล์นี้ไม่รองรับ — รับเฉพาะ .cpp .rs .py",
  refusalLanguageMismatch: "นามสกุลไฟล์ไม่ตรงกับภาษาที่เลือก",
  sourceSize: "{bytes} ไบต์",
  localeSwitchLabel: "ภาษา",
} as const;

export type CopyKey = keyof typeof th;
export type Copy = Record<CopyKey, string>;

const en: Copy = {
  brand: "cms-learn",
  langTh: "TH",
  langEn: "EN",
  taskCrumb: "task",
  taskFacts: "task facts",
  limits: "limits",
  timeLimit: "time",
  memoryLimit: "memory",
  difficulty: "difficulty",
  topics: "topics",
  origin: "origin",
  originOriginal: "original",
  originImported: "imported",
  originAi: "AI-generated",
  checker: "checker",
  checkerStandard: "standard",
  checkerToken: "token",
  checkerTestlib: "testlib",
  checkerInteractive: "interactive",
  statusDraft: "draft",
  statusVerified: "verified",
  statusPublished: "published",
  statusRejected: "rejected",
  draftBanner: "This task is not verified yet — it is not student material.",
  rejectedBanner: "This task was rejected — do not teach from it until it is fixed.",
  samples: "samples",
  sampleN: "sample {n}",
  sampleInput: "input",
  sampleOutput: "output",
  openSubmit: "write code →",
  backToTask: "← back to the task",
  submitTitle: "submit code",
  submitIntro: "Type your solution below, or upload a .cpp .rs .py file.",
  languageLabel: "language",
  languageCpp: "C++",
  languageRust: "Rust",
  languagePython: "Python",
  sourceLabel: "your code",
  sourcePlaceholder: "// type your solution here",
  uploadLabel: "or upload a file",
  uploadHint: "accepts .cpp .rs .py, up to {kb} KB",
  fileLoaded: "loaded: {name}",
  clearSource: "clear",
  submitButton: "submit",
  noticeHeading: "submission is not open",
  noticeJudge: "The judge is not installed — step 003.4 is waiting on its host, so nothing is graded and no verdict exists.",
  noticeUnverified: "This task is not verified, so it cannot accept submissions.",
  refusalEmpty: "no code yet — type or upload something first",
  refusalTooLarge: "file is larger than {kb} KB",
  refusalBadExtension: "that extension is not accepted — only .cpp .rs .py",
  refusalLanguageMismatch: "the file extension does not match the selected language",
  sourceSize: "{bytes} bytes",
  localeSwitchLabel: "language",
};

const dictionaries: Record<Locale, Copy> = { th, en };

export const copy = (locale: Locale): Copy => dictionaries[locale];

/** `{name}` placeholders, filled from a record — never string concatenation at a call site. */
export const fill = (template: string, values: Record<string, string | number>): string =>
  template.replace(/\{(\w+)\}/g, (whole, key: string) => {
    const value = values[key];
    return value === undefined ? whole : String(value);
  });

export const statusLabel = (current: TaskStatus, dictionary: Copy): string => {
  switch (current) {
    case "draft":
      return dictionary.statusDraft;
    case "verified":
      return dictionary.statusVerified;
    case "published":
      return dictionary.statusPublished;
    case "rejected":
      return dictionary.statusRejected;
  }
};

export const originLabel = (kind: string, dictionary: Copy): string => {
  switch (kind) {
    case "original":
      return dictionary.originOriginal;
    case "imported":
      return dictionary.originImported;
    case "ai":
      return dictionary.originAi;
    default:
      return kind;
  }
};

export const checkerLabel = (kind: string, dictionary: Copy): string => {
  switch (kind) {
    case "standard":
      return dictionary.checkerStandard;
    case "token":
      return dictionary.checkerToken;
    case "testlib":
      return dictionary.checkerTestlib;
    case "interactive":
      return dictionary.checkerInteractive;
    default:
      return kind;
  }
};
