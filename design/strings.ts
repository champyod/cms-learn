import { type Locale } from "./locale.tsx";

// The shell's words and the fragments a page derives itself: strings no page fixture owns. Every
// string a fixture owns is translated in fixtures.ts, at the data supply; this catalogue holds only
// what no fixture carries — the navigation, the footer, and the settings page's derived sentences.
export interface UiStrings {
  nav_curriculum: string;
  nav_tasks: string;
  nav_progress: string;
  nav_search: string;
  nav_search_label: string;
  nav_sign_in: string;
  nav_level: string;
  level_name: string;
  any_level_label: string;
  footer_notice: string;
  unread_note: string;
  secret_hint: string;
  effect_hot: string;
  effect_cold: string;
  stored_sealed: string;
}

const EN: UiStrings = {
  nav_curriculum: "Curriculum",
  nav_tasks: "All tasks",
  nav_progress: "Progress",
  nav_search: "Search tasks",
  nav_search_label: "Search tasks",
  nav_sign_in: "Sign in",
  nav_level: "Level",
  level_name: "Camp 1",
  any_level_label: "All levels",
  footer_notice: "Thai and English content live on the same page",
  unread_note:
    "Only the settings the system reads are offered. The rest are catalogued and unread, and are recorded rather than shown.",
  secret_hint: "Leave empty to keep the current value",
  effect_hot: "takes effect immediately",
  effect_cold:
    "takes effect after the api service restarts; the running service keeps the old value until then",
  stored_sealed: " · stored sealed",
};

const TH: UiStrings = {
  nav_curriculum: "หลักสูตร",
  nav_tasks: "แบบฝึกหัดทั้งหมด",
  nav_progress: "ความก้าวหน้า",
  nav_search: "ค้นหาโจทย์",
  nav_search_label: "ค้นหาโจทย์",
  nav_sign_in: "เข้าสู่ระบบ",
  nav_level: "ระดับ",
  level_name: "ค่าย 1",
  any_level_label: "ทุกระดับ",
  footer_notice: "เนื้อหาภาษาไทยและอังกฤษอยู่ในหน้าเดียวกัน",
  unread_note:
    "มีเฉพาะการตั้งค่าที่ระบบอ่านจริงเท่านั้น ส่วนที่เหลือถูกบันทึกไว้ในบัญชีและไม่ถูกอ่าน",
  secret_hint: "ปล่อยว่างไว้เพื่อคงค่าเดิม",
  effect_hot: "มีผลทันที",
  effect_cold: "มีผลหลังบริการ api รีสตาร์ท; บริการที่กำลังรันยังใช้ค่าเดิมจนกว่านั้น",
  stored_sealed: " · เก็บแบบปิดผนึก",
};

const UI: Record<Locale, UiStrings> = { th: TH, en: EN };

export const uiStrings = (locale: Locale): UiStrings => UI[locale];
