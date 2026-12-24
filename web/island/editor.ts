import { Compartment, EditorState, Facet, type Extension, type Range } from "@codemirror/state";
import {
  Decoration,
  type DecorationSet,
  EditorView,
  lineNumbers,
  ViewPlugin,
  type ViewUpdate,
} from "@codemirror/view";

import { tokenizeLine, type ScanState } from "./languages.ts";

// Writes every change back into the textarea the form posts: the island is presentation, and a page
// where this script never loads keeps submitting the field it rendered.
const ISLAND_SELECTOR = '[data-island="editor"]';
const MIN_EDITOR_HEIGHT = "21rem";

function submitsOnCtrlEnter(event: KeyboardEvent, field: HTMLElement): void {
  if (event.key !== "Enter" || !(event.ctrlKey || event.metaKey)) {
    return;
  }
  const form = field.closest("form");
  if (form !== null) {
    event.preventDefault();
    form.requestSubmit();
  }
}

const LANGUAGE_FACET = Facet.define<string, string>({
  combine: (values) => (values.length === 0 ? "cpp" : values[values.length - 1]),
});

function tokenDecorations(view: EditorView): DecorationSet {
  const language = view.state.facet(LANGUAGE_FACET);
  const ranges: Range<Decoration>[] = [];
  const state: ScanState = { inBlockComment: false };
  for (const { from, to } of view.visibleRanges) {
    let position = from;
    while (position <= to) {
      const line = view.state.doc.lineAt(position);
      for (const span of tokenizeLine(line.text, language, state)) {
        ranges.push(
          Decoration.mark({ class: "cm-tok-" + span.kind }).range(
            line.from + span.from,
            line.from + span.to,
          ),
        );
      }
      position = line.to + 1;
    }
  }
  return Decoration.set(ranges, true);
}

const HIGHLIGHT_PLUGIN = ViewPlugin.fromClass(
  class {
    decorations: DecorationSet;
    constructor(view: EditorView) {
      this.decorations = tokenDecorations(view);
    }
    update(update: ViewUpdate) {
      if (update.docChanged || update.viewportChanged || update.transactions.length > 0) {
        this.decorations = tokenDecorations(update.view);
      }
    }
  },
  { decorations: (plugin) => plugin.decorations },
);

function languageExtension(language: string): Extension {
  return LANGUAGE_FACET.of(language);
}

const BASE_EXTENSIONS: Extension[] = [
  lineNumbers(),
  HIGHLIGHT_PLUGIN,
  EditorView.lineWrapping,
  EditorView.theme({
    "&": {
      minHeight: MIN_EDITOR_HEIGHT,
      color: "var(--text)",
      fontSize: "var(--editor-font-size, var(--font-size))",
    },
    "&.cm-focused": { outline: "2px solid var(--accent)", outlineOffset: "2px" },
    ".cm-scroller": {
      fontFamily: "var(--font-mono)",
      lineHeight: "var(--lh)",
      overflow: "auto",
    },
    ".cm-content": { caretColor: "var(--accent)", lineHeight: "var(--lh)" },
    ".cm-line": { lineHeight: "var(--lh)" },
    ".cm-selectionBackground, ::selection": { background: "var(--accent-soft)" },
    "&.cm-focused > .cm-scroller > .cm-selectionLayer .cm-selectionBackground": {
      background: "var(--accent-soft)",
    },
    ".cm-gutters": { background: "var(--surface)", color: "var(--muted)", border: "none" },
    ".cm-tok-keyword": { color: "var(--accent)" },
    ".cm-tok-typeName": { color: "var(--info)" },
    ".cm-tok-string": { color: "var(--ok)" },
    ".cm-tok-comment": { color: "var(--muted)" },
    ".cm-tok-number": { color: "var(--warn)" },
    ".cm-tok-meta": { color: "var(--warn)" },
  }),
];

function contentAttributes(field: HTMLTextAreaElement): Extension {
  const attributes: Record<string, string> = {
    spellcheck: "false",
    autocapitalize: "off",
    autocorrect: "off",
    "aria-label": "Source code",
  };
  const labelledBy = field.getAttribute("aria-labelledby");
  if (labelledBy !== null && labelledBy !== "") {
    attributes["aria-labelledby"] = labelledBy;
  }
  const describedBy = field.getAttribute("aria-describedby");
  if (describedBy !== null && describedBy !== "") {
    attributes["aria-describedby"] = describedBy;
  }
  const invalid = field.getAttribute("aria-invalid");
  if (invalid !== null && invalid !== "") {
    attributes["aria-invalid"] = invalid;
  }
  return EditorView.contentAttributes.of(attributes);
}

function findSourceField(container: HTMLElement): HTMLTextAreaElement | null {
  const fieldName = container.dataset.field;
  if (fieldName === undefined) {
    return null;
  }
  const field = document.getElementById(fieldName);
  return field instanceof HTMLTextAreaElement ? field : null;
}

function initialLanguage(container: HTMLElement): string {
  const select = document.getElementById("language");
  if (select instanceof HTMLSelectElement && select.value !== "") {
    return select.value;
  }
  return container.dataset.language ?? "cpp";
}

function bindLanguageSelect(language: Compartment, view: EditorView): void {
  const select = document.getElementById("language");
  if (!(select instanceof HTMLSelectElement)) {
    return;
  }
  select.addEventListener("change", () => {
    view.dispatch({ effects: language.reconfigure(languageExtension(select.value)) });
  });
}

function mount(container: HTMLElement): void {
  const field = findSourceField(container);
  if (field === null) {
    return;
  }
  // Mounting inside a shadow root makes style-mod use constructed stylesheets, so the editor keeps
  // its styles while the page enforces style-src 'self' without inline style blocks.
  const host = document.createElement("div");
  const shadow = host.attachShadow({ mode: "open" });
  const mountPoint = document.createElement("div");
  shadow.appendChild(mountPoint);
  const language = new Compartment();
  try {
    const view = new EditorView({
      state: EditorState.create({
        doc: field.value,
        extensions: [
          ...BASE_EXTENSIONS,
          contentAttributes(field),
          language.of(languageExtension(initialLanguage(container))),
          EditorView.updateListener.of((update) => {
            if (update.docChanged) {
              field.value = update.state.doc.toString();
            }
          }),
        ],
      }),
      parent: mountPoint,
    });
    bindLanguageSelect(language, view);
    container.appendChild(host);
    container.hidden = false;
    field.hidden = true;
  } catch {
    field.hidden = false;
    container.hidden = true;
  }
}

function start(): void {
  const container = document.querySelector<HTMLElement>(ISLAND_SELECTOR);
  if (container !== null) {
    mount(container);
  }
  document.addEventListener("keydown", (event) => {
    const target = event.target;
    if (!(target instanceof HTMLElement)) {
      return;
    }
    const isSource = (target instanceof HTMLTextAreaElement && target.name === "source") ||
      target.closest(".cm-editor") !== null;
    if (isSource) {
      submitsOnCtrlEnter(event, target);
    }
  });
}

if (document.readyState === "loading") {
  document.addEventListener("DOMContentLoaded", start, { once: true });
} else {
  start();
}
