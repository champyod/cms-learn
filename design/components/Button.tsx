export interface ButtonProps {
  variant?: "primary" | "ghost" | "outline" | "link";
  size?: "xs" | "sm" | "md";
  type?: "button" | "submit";
  href?: string;
  className?: string;
  children: React.ReactNode;
}

export function Button({ variant = "primary", size = "md", type = "submit", href, className = "", children }: ButtonProps) {
  const classes = variant === "link" ? "link link-hover text-sm" : `btn btn-${size} btn-${variant}`;
  const all = className === "" ? classes : `${classes} ${className}`;
  if (href !== undefined) {
    return (
      <a className={all} href={href}>
        {children}
      </a>
    );
  }
  return (
    <button className={all} type={type}>
      {children}
    </button>
  );
}
