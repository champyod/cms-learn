import settingsCatalogue from "../deploy/catalogue/settings.json";
import type { Locale } from "./locale.tsx";

// The settings catalogue is the source of the form: the page renders whatever this file declares, so a key
// enters the UI only by being in the catalogue, and a tier is enforced by the same declaration.
export type SettingKind = "bool" | "int" | "text";
export type SettingTier = "public" | "operator" | "secret";

type CatalogueEntry = (typeof settingsCatalogue)["settings"][number];

export type SettingEntry = {
  [K in keyof CatalogueEntry]: CatalogueEntry[K];
};

export type SettingsCatalogue = typeof settingsCatalogue;

export interface SettingsFixture {
  site_name: string;
  title: string;
  lede: string;
  submit_label: string;
  /// The group this request renders. The page shows one group at a time, so a request names the one it wants.
  group: string;
  settings: SettingEntry[];
}

/// A setting key's first segment is its group: `mail.password` belongs to `mail`.
export function groupOf(key: string): string {
  const separator = key.indexOf(".");
  return separator === -1 ? key : key.slice(0, separator);
}

/// The group tabs name the domain a reader is about to edit, not its catalogue prefix. A group this
/// table does not know falls back to the prefix itself, so a new catalogue domain is never a blank tab.
const GROUP_LABELS: Record<string, { en: string; th: string }> = {
  site: { en: "Site", th: "ไซต์และการลงทะเบียน" },
  identity: { en: "Identity", th: "ตัวตนและการเข้าสู่ระบบ" },
  mail: { en: "Mail", th: "ไปรษณีย์" },
};

export function groupLabel(group: string, locale: "th" | "en"): string {
  return GROUP_LABELS[group]?.[locale] ?? group;
}

/// The field labels name what the value does, in the reader's language; the key stays beside it, because
/// the key is what the form posts and what the CLI and plan use. An unknown key labels itself.
const SETTING_LABELS: Record<string, { en: string; th: string }> = {
  "site.name": { en: "Site name", th: "ชื่อไซต์" },
  "site.registration_open": { en: "Registration open", th: "เปิดรับสมัคร" },
  "site.registration_domain_allowlist": {
    en: "Registration domain allowlist",
    th: "โดเมนที่อนุญาตให้สมัคร",
  },
  "site.registration_requires_approval": {
    en: "Registration requires approval",
    th: "การสมัครต้องได้รับอนุมัติ",
  },
  "site.registration_requires_email": {
    en: "Registration requires e-mail",
    th: "การสมัครต้องยืนยันอีเมล",
  },
  "identity.session_absolute_hours": {
    en: "Absolute session lifetime (hours)",
    th: "อายุเซสชันสูงสุด (ชั่วโมง)",
  },
  "identity.password_min_length": {
    en: "Minimum password length",
    th: "ความยาวรหัสผ่านขั้นต่ำ",
  },
  "identity.elevation_minutes": {
    en: "Elevation window (minutes)",
    th: "หน้าต่างการยกระดับสิทธิ์ (นาที)",
  },
  "identity.argon2_memory_kib": {
    en: "Argon2 memory cost (KiB)",
    th: "หน่วยความจำของ Argon2 (KiB)",
  },
  "identity.argon2_iterations": {
    en: "Argon2 iterations",
    th: "รอบการทำซ้ำของ Argon2",
  },
  "mail.enabled": { en: "Mail enabled", th: "เปิดใช้การส่งอีเมล" },
  "mail.host": { en: "SMTP host", th: "โฮสต์ SMTP" },
  "mail.port": { en: "SMTP port", th: "พอร์ต SMTP" },
  "mail.username": { en: "SMTP username", th: "ชื่อผู้ใช้ SMTP" },
  "mail.password": { en: "SMTP password", th: "รหัสผ่าน SMTP" },
  "mail.from_address": { en: "From address", th: "ที่อยู่ผู้ส่ง" },
  "mail.starttls": { en: "Require STARTTLS", th: "บังคับใช้ STARTTLS" },
};

export function settingLabel(key: string, locale: "th" | "en"): string {
  return SETTING_LABELS[key]?.[locale] ?? key;
}

const catalogue: SettingsCatalogue = settingsCatalogue;

export const settingsFixture: Record<Locale, SettingsFixture> = {
  th: {
    site_name: "CMS Learn",
    title: "ตั้งค่า",
    lede: "ค่าที่ระบบอ่านจริง แต่ละรายการมีชั้นการเข้าถึงกำกับ",
    submit_label: "บันทึก",
    group: groupOf(catalogue.settings[0]?.key ?? ""),
    settings: catalogue.settings,
  },
  en: {
    site_name: "CMS Learn",
    title: "Settings",
    lede: "The values the system reads, each with its access tier.",
    submit_label: "Save",
    group: groupOf(catalogue.settings[0]?.key ?? ""),
    settings: catalogue.settings,
  },
};
