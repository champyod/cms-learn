export function FluidBox({ label, children }: { label: string; children: React.ReactNode }) {
  return (
    <div box-="square" shear-="top" className="fluid-box" fluid-box="">
      <canvas className="fluid-canvas" aria-hidden="true" />
      <div className="fluid-box-header">
        <span is-="badge" variant-="foreground0" className="edge-badge">
          {label}
        </span>
      </div>
      <div className="fluid-box-content">{children}</div>
    </div>
  );
}
