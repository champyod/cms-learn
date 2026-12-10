import type { Mode } from "../slots.ts";

// A text field as a prompt line: a chevron where the answer goes, one rule under it, and the label as the
// prompt itself. It is a component rather than a class so the marker, the rule and the focus behaviour
// travel together and no page can take half of the treatment.
//
// The mode is accepted and not read: every word arrives already slotted by the page, and the marker is
// markup rather than a value, so the template needs no placeholder of its own.
export interface PromptFieldProps {
  mode: Mode;
  /// The field's own name, which is what the form posts.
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
        {/* The marker is decoration around the field, never its value, so it is hidden from a reader that
            cannot see it and from anything that copies the line. */}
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
