(() => {
  const colors = {
    bg: [20, 18, 16],
    surface3: [38, 33, 25],
    text: [236, 229, 218],
    muted: [173, 163, 149],
    accent: [16, 185, 129],
    accentInk: [4, 18, 12],
    heroBorderIdle: [50, 44, 37],
    blockIdleBorder: [26, 59, 46],
    watercolorPalette: [],
    wallPalette: [],
    isLight: false,
  };

  function parseColor(str, fallback) {
    if (!str) return fallback;
    const m = str.match(/rgba?\((\d+),\s*(\d+),\s*(\d+)/);
    if (m) return [Number(m[1]), Number(m[2]), Number(m[3])];
    const hex = str.trim();
    if (/^#[0-9a-f]{6}$/i.test(hex)) {
      return [
        parseInt(hex.slice(1, 3), 16),
        parseInt(hex.slice(3, 5), 16),
        parseInt(hex.slice(5, 7), 16),
      ];
    }
    return fallback;
  }

  function mixRgb(a, b, t) {
    return [
      Math.round(a[0] + (b[0] - a[0]) * t),
      Math.round(a[1] + (b[1] - a[1]) * t),
      Math.round(a[2] + (b[2] - a[2]) * t),
    ];
  }

  function smoothstep(edge0, edge1, x) {
    const k = Math.max(0, Math.min(1, (x - edge0) / (edge1 - edge0)));
    return k * k * (3 - 2 * k);
  }

  function paperGrain(c, sr) {
    const n = Math.sin(c * 12.9898 + sr * 78.233) * 43758.5453;
    const frac = n - Math.floor(n);
    return 0.84 + frac * 0.3;
  }

  function samplePalette(u, pal) {
    const ping = 0.5 - 0.5 * Math.cos(u * Math.PI);
    const scaled = ping * (pal.length - 1);
    const i0 = Math.floor(scaled);
    const i1 = Math.min(pal.length - 1, i0 + 1);
    const f = scaled - i0;
    const s = f * f * (3 - 2 * f);

    const c0 = pal[i0];
    const c1 = pal[i1];
    return [
      Math.round(c0[0] + (c1[0] - c0[0]) * s),
      Math.round(c0[1] + (c1[1] - c0[1]) * s),
      Math.round(c0[2] + (c1[2] - c0[2]) * s),
    ];
  }

  function fluidColor(x, y, t, cx, cy, vx, vy, pal, phaseShift) {
    const nx = (x - cx) * 0.005;
    const ny = (y - cy) * 0.005;

    const flowX = x * 0.0045 - vx * 0.008 + Math.sin(y * 0.008 + t * 0.55 + phaseShift) * 1.35;
    const flowY = y * 0.0045 - vy * 0.008 + Math.cos(x * 0.0075 - t * 0.48 + phaseShift) * 1.35;

    const wave =
      0.52 * Math.sin(flowX + Math.cos(flowY - t * 0.45)) +
      0.3 * Math.cos(flowY * 1.15 - Math.sin(flowX + t * 0.38)) +
      0.18 * Math.sin((nx + ny) * 1.2 - t * 0.65);

    const u = wave * 0.65 + t * 0.16 + (nx + ny) * 0.22 + phaseShift * 0.35;
    return samplePalette(u, pal);
  }

  function fluidWarp(x, y, t) {
    return (
      Math.sin(x * 0.019 + t * 0.9) * Math.cos(y * 0.021 - t * 0.75) +
      0.5 * Math.sin((x - y) * 0.015 + t * 1.05)
    );
  }

  function refreshThemeColors() {
    const cs = getComputedStyle(document.documentElement);
    const isLight = cs.getPropertyValue("--bg").trim().toLowerCase() === "#f7f8f3";

    const bg = parseColor(cs.getPropertyValue("--bg"), isLight ? [247, 248, 243] : [20, 18, 16]);
    const surface3 = parseColor(
      cs.getPropertyValue("--surface-3"),
      isLight ? [229, 231, 221] : [38, 33, 25],
    );
    const text = parseColor(cs.getPropertyValue("--text"), isLight ? [22, 26, 18] : [236, 229, 218]);
    const muted = parseColor(
      cs.getPropertyValue("--muted"),
      isLight ? [79, 70, 57] : [173, 163, 149],
    );
    const accent = parseColor(cs.getPropertyValue("--accent"), isLight ? [8, 96, 67] : [16, 185, 129]);

    const washDeep = mixRgb(surface3, accent, 0.45);
    const washMid = mixRgb(muted, accent, 0.58);
    const washSoft = mixRgb(text, accent, 0.65);
    const wallGlowBright = mixRgb(accent, text, isLight ? 0.15 : 0.35);

    Object.assign(colors, {
      bg,
      surface3,
      text,
      muted,
      accent,
      accentInk: parseColor(
        cs.getPropertyValue("--accent-ink"),
        isLight ? [255, 255, 255] : [4, 18, 12],
      ),
      heroBorderIdle: parseColor(
        cs.getPropertyValue("--hero-border-idle"),
        isLight ? [220, 222, 210] : [50, 44, 37],
      ),
      blockIdleBorder: parseColor(
        cs.getPropertyValue("--block-idle-border"),
        isLight ? [184, 205, 196] : [26, 59, 46],
      ),
      watercolorPalette: [washDeep, washMid, washSoft],
      wallPalette: [washMid, accent, wallGlowBright],
      isLight,
    });
  }

  const boxes = [];
  let rafPending = false;

  function measureChLh(el) {
    const probe = document.createElement("span");
    probe.style.position = "absolute";
    probe.style.visibility = "hidden";
    probe.style.whiteSpace = "pre";
    probe.style.font = "inherit";
    probe.textContent = "0".repeat(200);
    el.appendChild(probe);

    const rect = probe.getBoundingClientRect();
    const cs = getComputedStyle(el);
    const chW = rect.width / 200 || 9.6;
    const lh = parseFloat(cs.lineHeight) || parseFloat(cs.fontSize) * 1.7 || 27.2;
    probe.remove();
    return { chW, lh };
  }

  function edgeIntensity(state, mx, my, lh) {
    const { pointer } = state;
    const edgeProxRadius = Math.max(lh * 6.0, 145);
    let intensity = 0;

    if (pointer.strength > 0.005) {
      const d = Math.hypot(mx - pointer.x, my - pointer.y);
      if (d < edgeProxRadius) {
        const prox = smoothstep(edgeProxRadius, 0, d);
        intensity = Math.max(intensity, Math.min(1, Math.pow(prox, 0.65) * 1.25 * pointer.strength));
      }
    }

    return intensity;
  }

  function computeEdgeColor(state, mx, my, t, lh, baseRgb, phaseShift) {
    const intensity = edgeIntensity(state, mx, my, lh);
    const [br, bg2, bb] = baseRgb;
    if (intensity <= 0.008) {
      return { css: `rgb(${br}, ${bg2}, ${bb})`, intensity: 0 };
    }
    const [cr, cg, cb] = fluidColor(
      mx,
      my,
      t,
      state.pointer.x,
      state.pointer.y,
      state.pointer.vx,
      state.pointer.vy,
      colors.wallPalette,
      phaseShift,
    );
    return {
      css: `rgb(${Math.round(br + (cr - br) * intensity)}, ${Math.round(
        bg2 + (cg - bg2) * intensity,
      )}, ${Math.round(bb + (cb - bb) * intensity)})`,
      intensity,
    };
  }

  function drawEdgeSegment(state, horizontal, fixedPos, start, end, thickness, t, lh, phaseShift) {
    const len = end - start;
    if (len <= 0) return;

    const { ctx } = state;
    const baseRgb = colors.heroBorderIdle;
    const step = 4;
    for (let pos = start; pos < end; pos += step) {
      const segLen = Math.min(step, end - pos);
      const mx = horizontal ? pos + segLen * 0.5 : fixedPos + thickness * 0.5;
      const my = horizontal ? fixedPos + thickness * 0.5 : pos + segLen * 0.5;
      ctx.fillStyle = computeEdgeColor(state, mx, my, t, lh, baseRgb, phaseShift).css;

      if (horizontal) {
        ctx.fillRect(pos, fixedPos, segLen, thickness);
      } else {
        ctx.fillRect(fixedPos, pos, thickness, segLen);
      }
    }
  }

  function drawBadgeEdgeBackground(state, t, lh, baseRgb, phaseShift) {
    const { edges, ctx, badgeEl } = state;
    if (badgeEl === null) return;
    const start = edges.badgeLeft;
    const end = edges.badgeRight;
    const top = edges.badgeTop;
    const height = edges.badgeHeight;
    if (end <= start || height <= 0) return;

    const step = 2;
    let maxIntensity = 0;

    for (let pos = start; pos < end; pos += step) {
      const segLen = Math.min(step, end - pos);
      const mx = pos + segLen * 0.5;
      const res = computeEdgeColor(state, mx, edges.badgeMidY, t, lh, baseRgb, phaseShift);
      if (res.intensity > maxIntensity) maxIntensity = res.intensity;
      ctx.fillStyle = res.css;
      ctx.fillRect(pos, top, segLen, height);
    }

    const brightFactor = maxIntensity;
    const t0 = colors.text;
    const t1 = colors.bg;
    badgeEl.style.color = `rgb(${Math.round(t0[0] + (t1[0] - t0[0]) * brightFactor)}, ${Math.round(
      t0[1] + (t1[1] - t0[1]) * brightFactor,
    )}, ${Math.round(t0[2] + (t1[2] - t0[2]) * brightFactor)})`;
  }

  function renderBox(state, now, t, dt) {
    const rect = state.el.getBoundingClientRect();
    if (rect.right < -24 || rect.left > window.innerWidth + 24 || rect.height === 0) return;

    if (
      Math.abs(rect.width - state.w) > 0.5 ||
      Math.abs(rect.height - state.h) > 0.5 ||
      state.dpr !== Math.min(window.devicePixelRatio || 1, 2)
    ) {
      resizeBox(state, rect);
    }

    const { ctx, edges, dpr, w, h, pointer } = state;
    const strokeW = edges.strokeW;
    const { lh } = state.metric;

    const localTargetX = globalCursor.clientX - rect.left;
    const localTargetY = globalCursor.clientY - rect.top;
    const isInside =
      globalCursor.active && localTargetX >= 0 && localTargetX <= w && localTargetY >= 0 && localTargetY <= h;

    if (isInside) {
      if (!pointer.hasPrev) {
        pointer.x = localTargetX;
        pointer.y = localTargetY;
        pointer.prevX = localTargetX;
        pointer.prevY = localTargetY;
        pointer.hasPrev = true;
      } else {
        pointer.prevX = pointer.x;
        pointer.prevY = pointer.y;
        const follow = 1 - Math.exp(-dt * 22);
        pointer.x += (localTargetX - pointer.x) * follow;
        pointer.y += (localTargetY - pointer.y) * follow;
      }
      pointer.vx = pointer.vx * 0.85 + (pointer.x - pointer.prevX) * 0.7;
      pointer.vy = pointer.vy * 0.85 + (pointer.y - pointer.prevY) * 0.7;
    } else {
      pointer.hasPrev = false;
    }
    pointer.strength += ((isInside ? 1 : 0) - pointer.strength) * (1 - Math.exp(-dt * 12));

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);

    ctx.save();
    ctx.beginPath();
    ctx.rect(
      edges.left + strokeW,
      edges.top + strokeW,
      Math.max(0, edges.right - edges.left - strokeW),
      Math.max(0, edges.bottom - edges.top - strokeW),
    );
    ctx.clip();

    if (pointer.strength > 0.003) {
      const radius = Math.max(lh * 7.5, 66);
      const [wr, wg, wb] = fluidColor(
        pointer.x,
        pointer.y,
        t,
        pointer.x,
        pointer.y,
        pointer.vx,
        pointer.vy,
        colors.watercolorPalette,
        0,
      );
      const a = 0.12 * pointer.strength;
      const wash = ctx.createRadialGradient(pointer.x, pointer.y, 0, pointer.x, pointer.y, radius);
      wash.addColorStop(0, `rgba(${wr}, ${wg}, ${wb}, ${a})`);
      wash.addColorStop(0.6, `rgba(${wr}, ${wg}, ${wb}, ${a * 0.45})`);
      wash.addColorStop(1, `rgba(${wr}, ${wg}, ${wb}, 0)`);
      ctx.fillStyle = wash;
      ctx.fillRect(edges.left, edges.top, edges.right - edges.left, edges.bottom - edges.top);
    }

    ctx.restore();

    drawEdgeSegment(state, true, edges.top, edges.left, edges.right + strokeW, strokeW, t, lh, 0);
    drawEdgeSegment(state, true, edges.bottom, edges.left, edges.right + strokeW, strokeW, t, lh, 0);
    drawEdgeSegment(state, false, edges.left, edges.top, edges.bottom + strokeW, strokeW, t, lh, 0);
    drawEdgeSegment(state, false, edges.right, edges.top, edges.bottom + strokeW, strokeW, t, lh, 0);
    drawBadgeEdgeBackground(state, t, lh, colors.heroBorderIdle, 0);
  }

  function resizeBox(state, rect) {
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const w = rect.width;
    const h = rect.height;
    state.metric = measureChLh(state.el);
    const strokeW = 2;
    const { chW, lh } = state.metric;

    const badgeRect = state.badgeEl === null ? rect : state.badgeEl.getBoundingClientRect();
    const bLeft = Math.round(badgeRect.left - rect.left);
    const bTop = Math.round(badgeRect.top - rect.top);
    const bRight = Math.round(badgeRect.right - rect.left);
    const bBottom = Math.round(badgeRect.bottom - rect.top);

    state.edges = {
      left: Math.round(chW * 0.5 - strokeW * 0.5),
      top: Math.round(lh * 0.5 - strokeW * 0.5),
      right: Math.round(w - chW * 0.5 - strokeW * 0.5),
      bottom: Math.round(h - lh * 0.5 - strokeW * 0.5),
      badgeLeft: bLeft,
      badgeTop: bTop,
      badgeRight: bRight,
      badgeBottom: bBottom,
      badgeWidth: Math.max(0, bRight - bLeft),
      badgeHeight: Math.max(0, bBottom - bTop),
      badgeMidY: (bTop + bBottom) * 0.5,
      strokeW,
    };

    state.canvas.width = Math.max(1, Math.floor(w * dpr));
    state.canvas.height = Math.max(1, Math.floor(h * dpr));
    state.w = w;
    state.h = h;
    state.dpr = dpr;
  }

  const globalCursor = { clientX: 0, clientY: 0, active: false };

  window.addEventListener("pointermove", (e) => {
    globalCursor.clientX = e.clientX;
    globalCursor.clientY = e.clientY;
    globalCursor.active = true;
  });
  window.addEventListener("pointerdown", (e) => {
    globalCursor.clientX = e.clientX;
    globalCursor.clientY = e.clientY;
    globalCursor.active = true;
  });
  window.addEventListener("pointerleave", () => {
    globalCursor.active = false;
  });

  function mount(el) {
    if (el.__cmsFluid) return el.__cmsFluid;
    const existingCanvas = el.querySelector(".fluid-canvas");
    const canvas = existingCanvas || document.createElement("canvas");
    if (!existingCanvas) {
      canvas.className = "fluid-canvas";
      canvas.setAttribute("aria-hidden", "true");
      el.insertBefore(canvas, el.firstChild);
    }

    const state = {
      el,
      canvas,
      ctx: canvas.getContext("2d"),
      badgeEl: el.querySelector(".edge-badge"),
      edges: null,
      metric: null,
      dpr: 1,
      w: 0,
      h: 0,
      pointer: { x: 0, y: 0, vx: 0, vy: 0, prevX: 0, prevY: 0, hasPrev: false, strength: 0 },
    };
    el.__cmsFluid = state;
    el.classList.add("canvas-ready");
    boxes.push(state);
    resizeBox(state, el.getBoundingClientRect());
    scheduleFrame();
    return state;
  }

  function scan() {
    const found = document.querySelectorAll("[fluid-box]");
    for (let i = 0; i < found.length; i++) {
      mount(found[i]);
    }
  }

  function scheduleFrame() {
    if (rafPending) return;
    rafPending = true;
    window.requestAnimationFrame(frame);
  }

  let lastNow = performance.now();

  function frame(now) {
    rafPending = false;
    const dt = Math.min(0.05, Math.max(0.001, (now - lastNow) * 0.001));
    lastNow = now;
    const t = now * 0.001;

    let live = 0;
    for (let b = 0; b < boxes.length; b++) {
      if (!boxes[b].el.isConnected) continue;
      renderBox(boxes[b], now, t, dt);
      live++;
    }
    if (live > 0) scheduleFrame();
  }

  document.addEventListener("cms-face-change", () => {
    refreshThemeColors();
    for (let b = 0; b < boxes.length; b++) {
      if (boxes[b].el.isConnected) resizeBox(boxes[b], boxes[b].el.getBoundingClientRect());
    }
    scheduleFrame();
  });

  if (window.matchMedia) {
    const mq = window.matchMedia("(prefers-color-scheme: light)");
    if (mq.addEventListener) {
      mq.addEventListener("change", () => {
        if (!document.documentElement.hasAttribute("data-face")) {
          refreshThemeColors();
          for (let b = 0; b < boxes.length; b++) {
            if (boxes[b].el.isConnected) resizeBox(boxes[b], boxes[b].el.getBoundingClientRect());
          }
          scheduleFrame();
        }
      });
    }
  }

  refreshThemeColors();

  if (document.fonts && document.fonts.ready) {
    document.fonts.ready.then(() => {
      for (let b = 0; b < boxes.length; b++) {
        if (boxes[b].el.isConnected) resizeBox(boxes[b], boxes[b].el.getBoundingClientRect());
      }
      scheduleFrame();
    });
  }

  window.addEventListener("resize", () => {
    for (let b = 0; b < boxes.length; b++) {
      if (boxes[b].el.isConnected) resizeBox(boxes[b], boxes[b].el.getBoundingClientRect());
    }
    scheduleFrame();
  });

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", scan);
  } else {
    scan();
  }

  let scanQueued = false;
  const observer = new MutationObserver(() => {
    if (scanQueued) return;
    scanQueued = true;
    window.requestAnimationFrame(() => {
      scanQueued = false;
      scan();
    });
  });
  observer.observe(document.documentElement, { childList: true, subtree: true });

  window.CMSFluid = {
    colors,
    refresh: refreshThemeColors,
    mount,
    scan,
    parseColor,
    mixRgb,
    smoothstep,
    paperGrain,
    samplePalette,
    fluidColor,
    fluidWarp,
  };
})();
