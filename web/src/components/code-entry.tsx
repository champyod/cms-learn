"use client";

// The code-entry screen's only client component.
//
// Decision 7 (operator): an in-page editor **and** file upload, because the pilot runs on phones where
// a full IDE component is unusable. So this is a plain textarea with tab handling — it keeps the
// platform keyboard, the platform selection and the platform paste, and costs no dependency.
//
// The submit path is deliberately blocked: nothing grades code yet (003.4 waits on the judge host,
// and the `api` service does not exist). The refusal is rendered from `lib/submission.ts`, which is
// the same function the tests exercise, so the screen cannot quietly start claiming a verdict.
import { useRef, useState, type ChangeEvent, type KeyboardEvent } from "react";
import type { Copy } from "../lib/i18n";
import { fill } from "../lib/i18n";
import {
  LANGUAGE_EXTENSIONS,
  LANGUAGES,
  MAX_SOURCE_BYTES,
  checkSource,
  refusalMessage,
  submitSource,
  type Language,
  type SourceRefusal,
  type SubmitRefusal,
} from "../lib/submission";
import { Notice } from "./ui";

const languageLabel = (language: Language, copy: Copy): string => {
  switch (language) {
    case "cpp":
      return copy.languageCpp;
    case "rust":
      return copy.languageRust;
    case "python":
      return copy.languagePython;
  }
};

export const CodeEntry = ({ copy, servable }: { copy: Copy; servable: boolean }) => {
  const [language, setLanguage] = useState<Language>("cpp");
  const [source, setSource] = useState("");
  const [filename, setFilename] = useState<string | undefined>(undefined);
  const [refusal, setRefusal] = useState<SourceRefusal | SubmitRefusal | null>(null);
  const editor = useRef<HTMLTextAreaElement>(null);

  const onUpload = async (event: ChangeEvent<HTMLInputElement>): Promise<void> => {
    const file = event.target.files?.[0];
    if (!file) return;
    const text = await file.text();
    setFilename(file.name);
    setSource(text);
    const checked = checkSource({ language, source: text, filename: file.name });
    setRefusal(checked.ok ? null : checked.refusal);
  };

  const onKeyDown = (event: KeyboardEvent<HTMLTextAreaElement>): void => {
    if (event.key !== "Tab") return;
    event.preventDefault();
    const field = event.currentTarget;
    const { selectionStart, selectionEnd, value } = field;
    const next = `${value.slice(0, selectionStart)}  ${value.slice(selectionEnd)}`;
    setSource(next);
    requestAnimationFrame(() => {
      field.selectionStart = selectionStart + 2;
      field.selectionEnd = selectionStart + 2;
    });
  };

  const onSubmit = (): void => {
    const result = submitSource({ language, source, ...(filename === undefined ? {} : { filename }) }, servable);
    setRefusal(result.ok ? null : result.refusal);
  };

  const bytes = new TextEncoder().encode(source).length;

  return (
    <>
      <Notice heading={copy.noticeHeading} tone="warn">
        {servable ? copy.noticeJudge : copy.noticeUnverified}
      </Notice>

      <div style={{ marginTop: "var(--s-4)" }}>
        <label className="field">
          <span className="label">{copy.languageLabel}</span>
          <select
            value={language}
            onChange={(event) => {
              const next = LANGUAGES.find((candidate) => candidate === event.target.value);
              if (next) setLanguage(next);
            }}
          >
            {LANGUAGES.map((candidate) => (
              <option key={candidate} value={candidate}>
                {languageLabel(candidate, copy)} · {LANGUAGE_EXTENSIONS[candidate]}
              </option>
            ))}
          </select>
        </label>

        <label className="field">
          <span className="label">
            {copy.uploadLabel}
            {filename === undefined ? "" : ` — ${fill(copy.fileLoaded, { name: filename })}`}
          </span>
          <input type="file" accept={Object.values(LANGUAGE_EXTENSIONS).join(",")} onChange={onUpload} />
          <span className="hint">{fill(copy.uploadHint, { kb: MAX_SOURCE_BYTES / 1024 })}</span>
        </label>

        <label className="field">
          <span className="label">
            {copy.sourceLabel} · {fill(copy.sourceSize, { bytes })}
          </span>
          <textarea
            ref={editor}
            value={source}
            spellCheck={false}
            autoCapitalize="off"
            autoCorrect="off"
            placeholder={copy.sourcePlaceholder}
            onChange={(event) => {
              setSource(event.target.value);
              setRefusal(null);
            }}
            onKeyDown={onKeyDown}
          />
        </label>

        <div className="row">
          <button className="btn" type="button" onClick={onSubmit}>
            {copy.submitButton}
          </button>
          <button
            className="btn ghost"
            type="button"
            onClick={() => {
              setSource("");
              setFilename(undefined);
              setRefusal(null);
            }}
          >
            {copy.clearSource}
          </button>
        </div>

        {refusal === null ? null : (
          <div style={{ marginTop: "var(--s-3)" }}>
            <Notice heading={copy.noticeHeading} tone="bad" live>
              {refusalMessage(refusal, copy)}
            </Notice>
          </div>
        )}
      </div>
    </>
  );
};
