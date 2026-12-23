export function FluidBox({
  label,
  children,
  className = "",
  staticBorder = false,
}: {
  label: string;
  children: React.ReactNode;
  className?: string;
  staticBorder?: boolean;
}) {
  const all = className === "" ? "fluid-box" : `fluid-box ${className}`;
  return (
    <div box-="square" shear-="top" className={all} fluid-box={staticBorder ? undefined : ""}>
      {!staticBorder && <canvas className="fluid-canvas" aria-hidden="true" />}
      <div className="fluid-box-header">
        <span is-="badge" variant-="foreground0" className="edge-badge">
          {label}
        </span>
      </div>
      <div className="fluid-box-content">{children}</div>
    </div>
  );
}
