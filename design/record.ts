// The design decisions, applied by the dev server.
//
// docs/design-decisions.md records the choices taken in the decision track. The theme layer turns
// the decisions that map onto CSS variables into one declaration list and sets them on the document
// element, so the real pages render in the recorded direction without a second copy of the product.
// What the record does not yet fill keeps its shipped value from web/tokens.css. The answers below
// restate the decided rows of docs/design-decisions.md; a row marked open contributes nothing here.
const answers: Record<string, string[]> = {
  energy: ["balanced"],
  technicality: ["tool"],
  era: ["terminal"],
  voice: ["neutral"],
  logo: ["mark-word"],
  ground: ["warm-dark"],
  accent: ["emerald"],
  "accent-count": ["one-plus"],
  scheme: ["ink-emerald"],
  "light-set": ["deepened"],
  status: ["dual"],
  contrast: ["aaa"],
  theme: ["os"],
  "colour-hierarchy": ["type-plus-rule"],
  pairing: ["three"],
  "latin-face": ["inter"],
  "thai-face": ["prompt"],
  "display-face": ["serif"],
  scale: ["1.333"],
  "base-size": ["16"],
  measure: ["full"],
  hierarchy: ["all"],
  numerals: ["mono-slashed"],
  "code-face": ["distinct"],
  shell: ["split"],
  width: ["1024"],
  grid: ["single"],
  density: ["statement-air"],
  "nav-ia": ["three"],
  "header-info": ["set-links-search"],
  home: ["map"],
  "task-list": ["table"],
  spacing: ["4"],
  "muted-tone": ["darken"],
  radius: ["2"],
  elevation: ["thick"],
  texture: ["noise"],
  "button-prominence": ["solid"],
  "button-form": ["rect"],
  input: ["prompt-placeholder-chevron"],
  "topic-chooser": ["tokens-above-filtered-list"],
  table: ["sticky"],
  difficulty: ["number-dots-band"],
  empty: ["suggestion"],
  loading: ["skeleton"],
  error: ["page"],
  "error-page-layout": ["page-tui"],
  "statement-layout": ["resizable-collapsible"],
  "statement-mode": ["mixed"],
  editor: ["follow-page"],
  "submit-placement": ["floating-shortcut"],
  verdict: ["numbered-expand-in-place"],
  "sample-note": ["trace-the-example"],
  "sample-io": ["tabs-side-by-side-note"],
  limits: ["table"],
  "motion-level": ["a-win-worth-watching"],
  "motion-duration": ["400"],
  "motion-curve": ["spring"],
  "progress-anim": ["count-up"],
  sound: ["silent"],
  "lang-switch": ["header-select"],
  "locale-address": ["path-prefix"],
  "locale-first-visit": ["browser-fallback-base"],
  focus: ["accent-ring"],
  "text-size": ["browser-zoom"],
  "theme-toggle": ["header-icon"],
  "reduced-motion": ["always-honour"],
  "task-card": ["title-difficulty-topics-state"],
  paging: ["paged"],
  "pager-anatomy": ["page-numbers"],
  "statement-language": ["control-on-statement"],
};

interface GroundOption {
  bg: string;
  ink: string;
  muted: string;
  line: string;
  on: string;
  light: { bg: string; ink: string; acc: string; inkOn: string };
  radius: number;
  border: number;
}

const RATIO_STEPS: Record<string, number> = {
  "1.125": 1.125,
  "1.2": 1.2,
  "1.25": 1.25,
  "1.333": 1.333,
  "1.414": 1.414,
  "1.5": 1.5,
  "1.618": 1.618,
};

const CATALOGUE: Record<string, Record<string, GroundOption>> = {
  ground: {
    olive: { bg: "#0f110c", ink: "#e4ead6", muted: "#97a381", line: "#2f3826", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 0, border: 0 },
    "neutral-dark": { bg: "#0b0b0b", ink: "#e8e8e8", muted: "#9a9a9a", line: "#2a2a2a", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 0, border: 0 },
    "warm-dark": { bg: "#141210", ink: "#ece5da", muted: "#a3988a", line: "#322c25", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 0, border: 0 },
  },
  accent: {
    emerald: { bg: "#10b981", ink: "", muted: "", line: "", on: "#04120c", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 0, border: 0 },
  },
  "light-set": {
    deepened: { bg: "", ink: "", muted: "", line: "", on: "", light: { bg: "#f7f8f3", ink: "#161a12", acc: "#086043", inkOn: "#ffffff" }, radius: 0, border: 0 },
  },
  "muted-tone": {
    darken: { bg: "", ink: "", muted: "#ada395", line: "", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 0, border: 0 },
  },
  radius: {
    "0": { bg: "", ink: "", muted: "", line: "", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 0, border: 1 },
    "2": { bg: "", ink: "", muted: "", line: "", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 2, border: 1 },
    pill: { bg: "", ink: "", muted: "", line: "", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 999, border: 1 },
  },
  elevation: {
    thick: { bg: "", ink: "", muted: "", line: "", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 2, border: 2 },
    tone: { bg: "", ink: "", muted: "", line: "", on: "", light: { bg: "", ink: "", acc: "", inkOn: "" }, radius: 2, border: 0 },
  },
};

type Demo = (typeof CATALOGUE)["ground"]["warm-dark"];

const optionDemo = (dimensionId: string, optionId: string): Demo | undefined => {
  const dimension = CATALOGUE[dimensionId];
  if (dimension === undefined) return undefined;
  const chosen = answers[dimensionId];
  if (!Array.isArray(chosen) || chosen[0] !== optionId) return undefined;
  return dimension[optionId];
};

const spacingUnit = Number(answers.spacing?.[0]);

const scale = RATIO_STEPS[answers.scale?.[0] ?? "1.25"];
const base = Number(answers["base-size"]?.[0]) || 16;

const ground = optionDemo("ground", answers.ground?.[0] ?? "");
const accent = optionDemo("accent", answers.accent?.[0] ?? "");
const lightSet = optionDemo("light-set", answers["light-set"]?.[0] ?? "");
const mutedTone = optionDemo("muted-tone", answers["muted-tone"]?.[0] ?? "");
const radius = optionDemo("radius", answers.radius?.[0] ?? "");
const elevation = optionDemo("elevation", answers.elevation?.[0] ?? "");

const prefersLight =
  typeof window !== "undefined" &&
  window.matchMedia("(prefers-color-scheme: light)").matches;

const useLight = answers.theme?.[0] === "os" && prefersLight;

const face = useLight && lightSet ? lightSet.light : undefined;

const step = (n: number): string => `${+(base * (scale ?? 1.25) ** n).toFixed(1)}px`;

export const recordVariables: Record<string, string> = face
  ? {
      "--bg": face.bg,
      "--text": face.ink,
      "--accent": face.acc,
      "--accent-ink": face.inkOn,
      "--font-size": `${base}px`,
      "--font-size-sm": step(-1),
      "--font-size-xs": `${+(base / (scale ?? 1.25)).toFixed(1)}px`,
      "--font-size-lg": step(1),
      "--font-size-xl": step(3),
      ...(spacingUnit
        ? {
            "--s-1": `${spacingUnit}px`,
            "--s-2": `${spacingUnit * 2}px`,
            "--s-3": `${spacingUnit * 3}px`,
            "--s-4": `${spacingUnit * 4}px`,
            "--s-5": `${spacingUnit * 6}px`,
            "--s-6": `${spacingUnit * 8}px`,
          }
        : {}),
      ...(radius ? { "--radius": radius.radius === 999 ? "999px" : `${radius.radius}px` } : {}),
      ...(elevation ? { "--border-w": `${elevation.border}px` } : {}),
    }
  : {
      ...(ground
        ? {
            "--bg": ground.bg,
            "--text": ground.ink,
            "--muted": mutedTone?.muted ?? ground.muted,
            "--border": ground.line,
          }
        : {}),
      ...(accent ? { "--accent": accent.bg, "--accent-ink": accent.on } : {}),
      "--font-size": `${base}px`,
      "--font-size-sm": step(-1),
      "--font-size-xs": `${+(base / (scale ?? 1.25)).toFixed(1)}px`,
      "--font-size-lg": step(1),
      "--font-size-xl": step(3),
      ...(spacingUnit
        ? {
            "--s-1": `${spacingUnit}px`,
            "--s-2": `${spacingUnit * 2}px`,
            "--s-3": `${spacingUnit * 3}px`,
            "--s-4": `${spacingUnit * 4}px`,
            "--s-5": `${spacingUnit * 6}px`,
            "--s-6": `${spacingUnit * 8}px`,
          }
        : {}),
      ...(radius ? { "--radius": radius.radius === 999 ? "999px" : `${radius.radius}px` } : {}),
      ...(elevation ? { "--border-w": `${elevation.border}px` } : {}),
    };

export const applyRecord = (element: HTMLElement, override: string | null): void => {
  if (override === "off") {
    for (const name of Object.keys(recordVariables)) {
      element.style.removeProperty(name);
    }
    return;
  }
  for (const [name, value] of Object.entries(recordVariables)) {
    element.style.setProperty(name, value);
  }
};
