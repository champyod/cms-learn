import type { Mode } from "../slots.ts";

export interface PromptFieldProps {
  mode: Mode;
  name: string;
  label: string;
  type?: "text" | "email" | "password" | "search";
  autoComplete?: string;
  isRequired?: boolean;
  placeholder?: string;
}

export function PromptField({
  mode: _mode,
  name,
  label,
  type = "text",
  autoComplete,
  isRequired = false,
  placeholder,
}: PromptFieldProps) {
  const id = "field-" + name;
  return (
    <label className="block" htmlFor={id}>
      <span className="label-text">{label}</span>
      <span className="prompt-line mt-1">
        <span className="prompt-mark" aria-hidden="true">
          &rsaquo;
        </span>
        <input
          id={id}
          type={type}
          name={name}
          autoComplete={autoComplete}
          required={isRequired ? true : undefined}
          spellCheck={type === "text" ? false : undefined}
          placeholder={placeholder}
        />
      </span>
    </label>
  );
}
