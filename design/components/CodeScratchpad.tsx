import { useEffect, useRef } from "react";
import { defaultKeymap, history, historyKeymap, indentWithTab } from "@codemirror/commands";
import { bracketMatching, HighlightStyle, syntaxHighlighting } from "@codemirror/language";
import { Compartment, EditorState, type Extension } from "@codemirror/state";
import { EditorView, keymap, lineNumbers } from "@codemirror/view";
import { tags } from "@lezer/highlight";
import { languageExtension } from "../../web/island/languages.ts";

// Design-preview mirror of web/island/editor.ts: mounts the exact installed CodeMirror 6 + Lezer
// stack inside a shadow root using web/tokens.css variables, with proper lifecycle cleanup when
// navigating between tasks or changing language in the Vite preview.
const TOKEN_HIGHLIGHT_STYLE = HighlightStyle.define([
  {
    tag: [
      tags.keyword,
      tags.controlKeyword,
      tags.definitionKeyword,
      tags.moduleKeyword,
      tags.operatorKeyword,
    ],
    color: "var(--accent)",
  },
  {
    tag: [tags.typeName, tags.className, tags.namespace, tags.standard(tags.typeName)],
    color: "var(--info)",
  },
  {
    tag: [tags.string, tags.special(tags.string), tags.character, tags.regexp],
    color: "var(--ok)",
  },
  {
    tag: [tags.comment, tags.lineComment, tags.blockComment, tags.docComment],
    color: "var(--muted)",
  },
  {
    tag: [tags.number, tags.integer, tags.float, tags.bool, tags.null, tags.atom],
    color: "var(--warn)",
  },
  {
    tag: [tags.meta, tags.processingInstruction, tags.annotation, tags.macroName],
    color: "var(--warn)",
  },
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
      minHeight: "11lh",
      maxHeight: "20lh",
      backgroundColor: "var(--bg)",
      color: "var(--text)",
      fontSize: "var(--font-size)",
    },
    "&.cm-focused": { outline: "2px solid var(--accent)", outlineOffset: "-2px" },
    ".cm-scroller": {
      fontFamily: "var(--font-mono)",
      lineHeight: "var(--lh)",
      overflow: "auto",
      paddingBlock: "0.5lh",
    },
    ".cm-content": { caretColor: "var(--accent)", lineHeight: "var(--lh)" },
    ".cm-line": { lineHeight: "var(--lh)", paddingInline: "1ch" },
    ".cm-selectionBackground, ::selection": { background: "var(--accent-soft)" },
    "&.cm-focused > .cm-scroller > .cm-selectionLayer .cm-selectionBackground": {
      background: "var(--accent-soft)",
    },
    ".cm-gutters": {
      background: "var(--surface)",
      color: "var(--muted)",
      borderRight: "1px solid var(--border)",
      minWidth: "4ch",
    },
    ".cm-gutterElement": {
      paddingInline: "0.75ch",
      lineHeight: "var(--lh)",
    },
    ".cm-activeLine": {
      background: "color-mix(in srgb, var(--surface-2) 60%, transparent)",
    },
    ".cm-activeLineGutter": {
      background: "var(--surface-2)",
      color: "var(--text)",
    },
    ".cm-matchingBracket": {
      background: "var(--accent-soft)",
      outline: "1px solid var(--accent)",
    },
  }),
];

export interface CodeScratchpadProps {
  value: string;
  language: string;
  resetToken: number;
  ariaLabel: string;
  onChange: (next: string) => void;
  onSubmitShortcut?: () => void;
}

export function CodeScratchpad({
  value,
  language,
  resetToken,
  ariaLabel,
  onChange,
  onSubmitShortcut,
}: CodeScratchpadProps) {
  const hostRef = useRef<HTMLDivElement | null>(null);
  const viewRef = useRef<EditorView | null>(null);
  const langCompartmentRef = useRef<Compartment | null>(null);
  const onChangeRef = useRef(onChange);
  const onSubmitRef = useRef(onSubmitShortcut);
  onChangeRef.current = onChange;
  onSubmitRef.current = onSubmitShortcut;

  useEffect(() => {
    const host = hostRef.current;
    if (host === null) {
      return;
    }
    const shadow = host.shadowRoot ?? host.attachShadow({ mode: "open" });
    shadow.innerHTML = "";
    const mountPoint = document.createElement("div");
    shadow.appendChild(mountPoint);

    const langCompartment = new Compartment();
    langCompartmentRef.current = langCompartment;

    const submitKeymap = keymap.of([
      {
        key: "Mod-Enter",
        run: () => {
          onSubmitRef.current?.();
          return true;
        },
      },
    ]);

    const view = new EditorView({
      state: EditorState.create({
        doc: value,
        extensions: [
          submitKeymap,
          ...BASE_EXTENSIONS,
          EditorView.contentAttributes.of({
            spellcheck: "false",
            autocapitalize: "off",
            autocorrect: "off",
            "aria-label": ariaLabel,
          }),
          langCompartment.of(languageExtension(language)),
          EditorView.updateListener.of((update) => {
            if (update.docChanged) {
              onChangeRef.current(update.state.doc.toString());
            }
          }),
        ],
      }),
      parent: mountPoint,
    });
    viewRef.current = view;

    return () => {
      view.destroy();
      viewRef.current = null;
      langCompartmentRef.current = null;
    };
    // Recreate editor only on explicit task/reset transitions.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [resetToken, ariaLabel]);

  useEffect(() => {
    const view = viewRef.current;
    const compartment = langCompartmentRef.current;
    if (view !== null && compartment !== null) {
      view.dispatch({ effects: compartment.reconfigure(languageExtension(language)) });
    }
  }, [language]);

  return <div ref={hostRef} className="task-editor-host" />;
}
