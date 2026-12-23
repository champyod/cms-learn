export interface ButtonProps {
  variant?: "primary" | "ghost" | "outline" | "danger" | "link";
  size?: "xs" | "sm" | "md";
  type?: "button" | "submit";
  href?: string;
  className?: string;
  style?: React.CSSProperties;
  children: React.ReactNode;
}

export function Button({ variant = "primary", size, type = "submit", href, className = "", style, children }: ButtonProps) {
  const classes =
    variant === "link"
      ? "link link-hover text-sm"
      : ["tui-btn", `tui-btn-${variant}`, size === "xs" ? "text-xs" : size === "sm" ? "text-sm" : undefined]
          .filter((part) => part !== undefined)
          .join(" ");
  const all = className === "" ? classes : `${classes} ${className}`;
  if (href !== undefined) {
    return (
      <a className={all} href={href} style={style}>
        {children}
      </a>
    );
  }
  return (
    <button className={all} type={type} style={style}>
      {children}
    </button>
  );
}
