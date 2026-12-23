import type { Mode } from "../slots.ts";

export interface PromptFieldProps {
  mode: Mode;
  name: string;
  label: string;
  type?: "text" | "email" | "password" | "search" | "number";
  autoComplete?: string;
  isRequired?: boolean;
  placeholder?: string;
  defaultValue?: string;
  className?: string;
}

export function PromptField({
  mode: _mode,
  name,
  label,
  type = "text",
  autoComplete,
  isRequired = false,
  placeholder,
  defaultValue,
  className = "",
}: PromptFieldProps) {
  const id = "field-" + name;
  const rootClass = className === "" ? "block" : `block ${className}`;
  return (
    <label className={rootClass} htmlFor={id}>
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
          defaultValue={defaultValue}
        />
      </span>
    </label>
  );
}
