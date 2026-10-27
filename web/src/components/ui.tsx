// Shared surfaces. One definition each, used by both screens — a second copy of a panel or a label in
// a page file is how two screens drift apart while both look correct on their own.
import type { ReactNode } from "react";

export const Panel = ({ children, pad = true }: { children: ReactNode; pad?: boolean }) => (
  <section className={pad ? "panel pad" : "panel"}>{children}</section>
);

export const Label = ({ children }: { children: ReactNode }) => <div className="label">{children}</div>;

export const Chip = ({
  children,
  tone = "muted",
}: {
  children: ReactNode;
  tone?: "muted" | "accent" | "warn" | "bad";
}) => <span className={tone === "muted" ? "chip" : `chip ${tone}`}>{children}</span>;

export const Notice = ({
  heading,
  children,
  tone = "warn",
  live = false,
}: {
  heading: string;
  children: ReactNode;
  tone?: "warn" | "bad";
  live?: boolean;
}) => (
  <div
    className={tone === "bad" ? "notice bad" : "notice"}
    {...(live ? { role: "status", "aria-live": "polite" as const } : {})}
  >
    <span className="label">{heading}</span>
    {children}
  </div>
);

/**
 * The language switch is a pair of real links, not a client toggle: the locale is part of the route,
 * so a shared URL opens in the language it was read in and the page needs no JavaScript to switch.
 */
export const LocaleSwitch = ({
  current,
  path,
  locales,
  label,
}: {
  current: string;
  path: string;
  locales: readonly string[];
  label: string;
}) => (
  <nav className="seg" aria-label={label}>
    {locales.map((locale) => (
      <a key={locale} href={`/${locale}${path}`} aria-current={locale === current ? "true" : undefined}>
        {locale.toUpperCase()}
      </a>
    ))}
  </nav>
);

export const BrandBar = ({ children }: { children?: ReactNode }) => (
  <div className="bar">
    <a className="brand" href="/">
      cms<b>-</b>learn
    </a>
    {children}
    <div className="grow" />
  </div>
);
