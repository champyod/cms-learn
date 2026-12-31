import { cpp } from "@codemirror/lang-cpp";
import { java } from "@codemirror/lang-java";
import { python } from "@codemirror/lang-python";
import { rust } from "@codemirror/lang-rust";
import type { Extension } from "@codemirror/state";

import {
  CANONICAL_LANGUAGE_TOKENS,
  resolveLanguageFamily,
  type CanonicalLanguageToken,
  type LanguageFamily,
} from "./language-map.ts";

export { CANONICAL_LANGUAGE_TOKENS, resolveLanguageFamily };
export type { CanonicalLanguageToken, LanguageFamily };

export function languageExtension(language: string): Extension {
  const family = resolveLanguageFamily(language);
  switch (family) {
    case "cpp":
      return cpp();
    case "python":
      return python();
    case "java":
      return java();
    case "rust":
      return rust();
    case null:
      return [];
  }
}
