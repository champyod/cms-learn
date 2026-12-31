import { defaultKeymap, history, historyKeymap, indentWithTab } from "@codemirror/commands";
import { bracketMatching, HighlightStyle, syntaxHighlighting } from "@codemirror/language";
import { Compartment, EditorState, type Extension } from "@codemirror/state";
import { EditorView, keymap, lineNumbers } from "@codemirror/view";
import { tags } from "@lezer/highlight";

import { languageExtension } from "./languages.ts";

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

const TOKEN_HIGHLIGHT_STYLE = HighlightStyle.define([
  { tag: [tags.keyword, tags.controlKeyword, tags.definitionKeyword, tags.moduleKeyword, tags.operatorKeyword], color: "var(--accent)" },
  { tag: [tags.typeName, tags.className, tags.namespace, tags.standard(tags.typeName)], color: "var(--info)" },
  { tag: [tags.string, tags.special(tags.string), tags.character, tags.regexp], color: "var(--ok)" },
  { tag: [tags.comment, tags.lineComment, tags.blockComment, tags.docComment], color: "var(--muted)" },
  { tag: [tags.number, tags.integer, tags.float, tags.bool, tags.null, tags.atom], color: "var(--warn)" },
  { tag: [tags.meta, tags.processingInstruction, tags.annotation, tags.macroName], color: "var(--warn)" },
  { tag: [tags.labelName], color: "var(--info)" },
]);

const BASE_EXTENSIONS: Extension[] = [
  lineNumbers(),
  history(),
  bracketMatching(),
  keymap.of([indentWithTab, ...defaultKeymap, ...historyKeymap]),
  syntaxHighlighting(TOKEN_HIGHLIGHT_STYLE),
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
    ".cm-matchingBracket": {
      background: "var(--accent-soft)",
      outline: "1px solid var(--accent)",
    },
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
  return container.dataset.language ?? "cpp17";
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
