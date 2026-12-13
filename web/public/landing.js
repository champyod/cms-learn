// The landing's watercolor engine: the boxed hero and the feature marquee.
//
// Ported from the AI-studio source, which is the source of truth for the behaviour: a cell grid is
// measured in character cells (`ch`, `lh`), the pointer lays a wet wash over the boxes it is inside,
// a click drops a ripple that rings outward from the cell it hit, and the marquee scrolls sideways on
// its own until a readout in the prose asks it to seek a feature.
//
// The design package renders this page from React two ways (the gallery and the template), and the
// canvas only exists in the shipped page: the preview shows the structure, the served page runs the
// watercolor. Every colour is read from the tokens at boot, so a face flip repaints through the same
// custom event the theme script dispatches.
(() => {
  const layout = {
    cellW: 10,
    cellH: 27.2,
    subH: 27.2 / 3,
    vpW: 0,
    vpH: 0,
    containerW: 0,
    blockW: 0,
    gapW: 0,
    period: 0,
    scrollX: 0,
  };

  let themeColors = {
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

  const pageBox = document.querySelector(".page-box");
  const marqueeViewport = document.querySelector(".marquee-viewport");
  const marqueeTrack = document.querySelector(".marquee-track");
  const controls = Array.from(document.querySelectorAll(".page-box, .feature-block")).map((boxEl) => ({
    boxEl,
    canvasEl: boxEl.querySelector(".grid-canvas"),
    ctx: boxEl.querySelector(".grid-canvas").getContext("2d"),
    badgeEl: boxEl.querySelector(".edge-badge"),
    titleEl: boxEl.querySelector(".title-double"),
    proseEl: boxEl.querySelector(".intro-prose"),
    btnEls: Array.from(boxEl.querySelectorAll(".block-btn")),
    colorIndex: boxEl.classList.contains("page-box") ? null : Number(boxEl.dataset.block ?? boxEl.dataset.featureIndex),
    charItems: [],
    activeLevel: 0,
    w: 0,
    h: 0,
    cols: 0,
    rows: 0,
    subRows: 0,
    edges: null,
    dpr: 1,
    cursorAlpha: new Float32Array(0),
    rippleAlpha: new Float32Array(0),
    cellR: new Float32Array(0),
    cellG: new Float32Array(0),
    cellB: new Float32Array(0),
    ripples: [],
    pointer: {
      x: 0,
      y: 0,
      vx: 0,
      vy: 0,
      prevX: 0,
      prevY: 0,
      hasPrev: false,
      strength: 0,
    },
  }));

  if (pageBox === null || marqueeViewport === null || marqueeTrack === null) {
    return;
  }

  let activeTargetKey = null;
  let seekAnim = null;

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

  function tokenizeNode(node, parentEl, isTitle, charItems) {
    if (node.nodeType === Node.TEXT_NODE) {
      const text = node.textContent;
      if (!text) return document.createTextNode("");

      const frag = document.createDocumentFragment();
      const role = isTitle
        ? "title"
        : parentEl.classList.contains("accent-mark")
          ? parentEl.hasAttribute("data-feature")
            ? "accent"
            : "title"
          : "muted";
      const parts = text.split(/(\s+)/);

      for (let i = 0; i < parts.length; i++) {
        const part = parts[i];
        if (!part) continue;
        if (/^\s+$/.test(part)) {
          frag.appendChild(document.createTextNode(" "));
          continue;
        }

        const wordSpan = document.createElement("span");
        wordSpan.className = "word-wrap";

        for (let j = 0; j < part.length; j++) {
          const chSpan = document.createElement("span");
          chSpan.textContent = part[j];
          wordSpan.appendChild(chSpan);
          charItems.push({
            el: chSpan,
            cx: 0,
            cy: 0,
            col: 0,
            row: 0,
            isTitle,
            role,
            rest: themeColors.text,
            wasLit: false,
          });
        }
        frag.appendChild(wordSpan);
      }
      return frag;
    }

    if (node.nodeType === Node.ELEMENT_NODE) {
      if (node.hasAttribute("is-") && node.getAttribute("is-") === "badge") {
        return node.cloneNode(true);
      }

      const clone = node.cloneNode(false);
      const children = Array.from(node.childNodes);
      for (let i = 0; i < children.length; i++) {
        clone.appendChild(tokenizeNode(children[i], node, isTitle, charItems));
      }
      return clone;
    }

    return node.cloneNode(true);
  }

  function initCharTokens(el, isTitle, charItems) {
    if (el === null) return;
    const snapshot = Array.from(el.childNodes);
    const frag = document.createDocumentFragment();
    for (let i = 0; i < snapshot.length; i++) {
      frag.appendChild(tokenizeNode(snapshot[i], el, isTitle, charItems));
    }
    el.textContent = "";
    el.appendChild(frag);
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

    themeColors = {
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
    };

    for (let b = 0; b < controls.length; b++) {
      const items = controls[b].charItems;
      for (let i = 0; i < items.length; i++) {
        const item = items[i];
        if (item.role === "title") item.rest = themeColors.text;
        else if (item.role === "accent") item.rest = themeColors.accent;
        else item.rest = themeColors.muted;
      }
    }
  }

  function measureCell() {
    const probe = document.createElement("span");
    probe.style.position = "absolute";
    probe.style.visibility = "hidden";
    probe.style.whiteSpace = "pre";
    probe.style.font = "inherit";
    probe.textContent = "0".repeat(200);
    pageBox.appendChild(probe);

    const rect = probe.getBoundingClientRect();
    const cs = getComputedStyle(pageBox);
    const cellW = rect.width / 200 || 9.6;
    const cellH = parseFloat(cs.lineHeight) || parseFloat(cs.fontSize) * 1.7 || 27.2;
    probe.remove();
    return { cellW, cellH };
  }

  function configureBoxGeometry(ctrl, w, h, totalCols, totalRows, cellW, cellH, dpr) {
    ctrl.boxEl.style.flex = "0 0 auto";
    ctrl.boxEl.style.width = `${w}px`;
    ctrl.boxEl.style.height = `${h}px`;
    ctrl.boxEl.style.minHeight = `${h}px`;

    ctrl.canvasEl.width = Math.max(1, Math.floor(w * dpr));
    ctrl.canvasEl.height = Math.max(1, Math.floor(h * dpr));

    const strokeW = 2;
    const boxRect = ctrl.boxEl.getBoundingClientRect();
    const badgeRect = ctrl.badgeEl === null ? boxRect : ctrl.badgeEl.getBoundingClientRect();

    const left = Math.round(cellW * 0.5 - strokeW * 0.5);
    const top = Math.round(cellH * 0.5 - strokeW * 0.5);
    const right = Math.round(w - cellW * 0.5 - strokeW * 0.5);
    const bottom = Math.round(h - cellH * 0.5 - strokeW * 0.5);

    const innerLeft = cellW;
    const innerTop = cellH;
    const innerRight = (totalCols - 1) * cellW;
    const innerBottom = (totalRows - 1) * cellH;

    const cols = Math.max(1, totalCols - 2);
    const rows = Math.max(1, totalRows - 2);
    const subRows = rows * 3;

    const bLeft = Math.round(badgeRect.left - boxRect.left);
    const bTop = Math.round(badgeRect.top - boxRect.top);
    const bRight = Math.round(badgeRect.right - boxRect.left);
    const bBottom = Math.round(badgeRect.bottom - boxRect.top);

    ctrl.edges = {
      left,
      top,
      right,
      bottom,
      innerLeft,
      innerTop,
      innerRight,
      innerBottom,
      badgeLeft: bLeft,
      badgeTop: bTop,
      badgeRight: bRight,
      badgeBottom: bBottom,
      badgeWidth: Math.max(0, bRight - bLeft),
      badgeHeight: Math.max(0, bBottom - bTop),
      badgeMidY: (bTop + bBottom) * 0.5,
      strokeW,
    };

    if (cols !== ctrl.cols || subRows !== ctrl.subRows) {
      const total = cols * subRows;
      ctrl.cursorAlpha = new Float32Array(total);
      ctrl.rippleAlpha = new Float32Array(total);
      ctrl.cellR = new Float32Array(total);
      ctrl.cellG = new Float32Array(total);
      ctrl.cellB = new Float32Array(total);
    }

    ctrl.w = w;
    ctrl.h = h;
    ctrl.cols = cols;
    ctrl.rows = rows;
    ctrl.subRows = subRows;
    ctrl.dpr = dpr;

    for (let i = 0; i < ctrl.charItems.length; i++) {
      const item = ctrl.charItems[i];
      const r = item.el.getBoundingClientRect();
      item.cx = r.left - boxRect.left + r.width * 0.5;
      item.cy = r.top - boxRect.top + r.height * 0.5;
      item.col = Math.max(0, Math.min(cols - 1, Math.floor((item.cx - innerLeft) / cellW)));
      item.row = Math.max(0, Math.min(rows - 1, Math.floor((item.cy - innerTop) / cellH)));
    }

    ctrl.boxEl.classList.add("canvas-ready");
  }

  for (let b = 0; b < controls.length; b++) {
    initCharTokens(controls[b].titleEl, true, controls[b].charItems);
    initCharTokens(controls[b].proseEl, false, controls[b].charItems);
  }
  refreshThemeColors();

  function resize() {
    refreshThemeColors();

    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const vpW = window.innerWidth;
    const vpH = window.innerHeight;
    const { cellW, cellH } = measureCell();
    const subH = cellH / 3;

    const totalCols = Math.max(8, Math.floor(vpW / cellW));
    const containerW = totalCols * cellW;

    const topbarInner = document.querySelector(".topbar-inner");
    if (topbarInner !== null) {
      topbarInner.style.width = `${containerW}px`;
    }

    pageBox.style.flex = "0 0 auto";
    pageBox.style.width = `${containerW}px`;
    pageBox.style.height = "auto";
    pageBox.style.minHeight = "0";
    const heroNaturalH = pageBox.getBoundingClientRect().height;
    const heroRows = Math.max(4, Math.round(heroNaturalH / cellH));
    const heroH = heroRows * cellH;
    configureBoxGeometry(controls[0], containerW, heroH, totalCols, heroRows, cellW, cellH, dpr);

    const blockCols = Math.max(12, Math.floor(totalCols * 0.5));
    const blockW = blockCols * cellW;
    const gapW = 2 * cellW;

    marqueeViewport.style.width = `${containerW}px`;
    marqueeTrack.style.gap = `${gapW}px`;

    const blocks = controls.filter((ctrl) => ctrl.colorIndex !== null);
    let maxNaturalBlockH = 0;
    for (let i = 0; i < blocks.length; i++) {
      const fb = blocks[i];
      fb.boxEl.style.width = `${blockW}px`;
      fb.boxEl.style.height = "auto";
      fb.boxEl.style.minHeight = "0";
      const nh = fb.boxEl.getBoundingClientRect().height;
      if (nh > maxNaturalBlockH) maxNaturalBlockH = nh;
    }

    const blockRows = Math.max(4, Math.round(maxNaturalBlockH / cellH));
    const blockH = blockRows * cellH;

    for (let i = 0; i < blocks.length; i++) {
      configureBoxGeometry(blocks[i], blockW, blockH, blockCols, blockRows, cellW, cellH, dpr);
    }

    const featureCount = Math.max(1, blocks.length / 2);
    const period = featureCount * (blockW + gapW);
    const prevScroll = layout.period > 0 ? (layout.scrollX / layout.period) * period : 0;

    layout.cellW = cellW;
    layout.cellH = cellH;
    layout.subH = subH;
    layout.vpW = vpW;
    layout.vpH = vpH;
    layout.containerW = containerW;
    layout.blockW = blockW;
    layout.gapW = gapW;
    layout.period = period;
    layout.scrollX = prevScroll % period;
  }

  function setActiveBox(key) {
    activeTargetKey = key;
    for (let b = 0; b < controls.length; b++) {
      const ctrl = controls[b];
      const isMatch =
        (key === "hero" && ctrl.colorIndex === null) ||
        (typeof key === "number" && ctrl.colorIndex === key);
      ctrl.boxEl.classList.toggle("is-active", isMatch);
    }
  }

  function scrollRightToFeature(featureIndex) {
    if (layout.period <= 0) return;

    const stepW = layout.blockW + layout.gapW;
    const targetLeft = (layout.containerW - layout.blockW) * 0.5;
    const rawMod = (targetLeft - featureIndex * stepW) % layout.period;
    const targetScrollX = (rawMod + layout.period) % layout.period;

    let delta = targetScrollX - layout.scrollX;
    if (delta <= 12) {
      delta += layout.period;
    }

    seekAnim = {
      startScrollX: layout.scrollX,
      delta,
      startTime: performance.now(),
      duration: Math.max(520, Math.min(1050, (delta / layout.period) * 1050)),
    };
  }

  function bindProseFeatureTriggers() {
    if (controls[0].proseEl === null) return;
    controls[0].proseEl.querySelectorAll("[data-feature]").forEach((trigger) => {
      const idx = Number(trigger.getAttribute("data-feature"));
      const fire = () => scrollRightToFeature(idx);
      trigger.addEventListener("click", fire);
      trigger.addEventListener("keydown", (e) => {
        if (e.key === "Enter" || e.key === " ") {
          e.preventDefault();
          fire();
        }
      });
    });
  }

  bindProseFeatureTriggers();

  const globalCursor = { clientX: -9999, clientY: -9999, active: false };
  const touchDrag = { active: false, pointerId: null, lastX: 0, moved: false };

  window.addEventListener("pointermove", (e) => {
    globalCursor.clientX = e.clientX;
    globalCursor.clientY = e.clientY;
    globalCursor.active = true;

    if (touchDrag.active && e.pointerId === touchDrag.pointerId && layout.period > 0) {
      const dx = e.clientX - touchDrag.lastX;
      if (Math.abs(dx) > 3) {
        touchDrag.moved = true;
        seekAnim = null;
      }
      if (touchDrag.moved) {
        layout.scrollX = (((layout.scrollX + dx) % layout.period) + layout.period) % layout.period;
      }
      touchDrag.lastX = e.clientX;
    }
  });

  marqueeViewport.addEventListener("pointerdown", (e) => {
    if (e.pointerType === "touch") {
      touchDrag.active = true;
      touchDrag.pointerId = e.pointerId;
      touchDrag.lastX = e.clientX;
      touchDrag.moved = false;
    }
  });

  window.addEventListener("pointerup", (e) => {
    if (touchDrag.active && e.pointerId === touchDrag.pointerId) {
      touchDrag.active = false;
      touchDrag.pointerId = null;
    }
  });

  window.addEventListener("pointerleave", () => {
    globalCursor.active = false;
  });

  window.addEventListener("pointerdown", (e) => {
    globalCursor.clientX = e.clientX;
    globalCursor.clientY = e.clientY;
    globalCursor.active = true;

    for (let b = 0; b < controls.length; b++) {
      const ctrl = controls[b];
      const rect = ctrl.boxEl.getBoundingClientRect();
      if (
        e.clientX >= rect.left &&
        e.clientX <= rect.right &&
        e.clientY >= rect.top &&
        e.clientY <= rect.bottom
      ) {
        setActiveBox(ctrl.colorIndex === null ? "hero" : ctrl.colorIndex);

        const px = e.clientX - rect.left;
        const py = e.clientY - rect.top;
        const { edges } = ctrl;
        const col = Math.floor((px - edges.innerLeft) / layout.cellW);
        const subRow = Math.floor((py - edges.innerTop) / layout.subH);

        ctrl.ripples.push({
          col,
          subRow,
          x: Math.max(
            edges.innerLeft,
            Math.min(edges.innerRight, edges.innerLeft + (col + 0.5) * layout.cellW),
          ),
          y: Math.max(
            edges.innerTop,
            Math.min(edges.innerBottom, edges.innerTop + (subRow + 0.5) * layout.subH),
          ),
          start: performance.now(),
        });
      }
    }
  });

  marqueeViewport.addEventListener(
    "wheel",
    (e) => {
      const horiz = Math.abs(e.deltaX) > 0 ? e.deltaX : e.shiftKey ? e.deltaY : 0;
      if (Math.abs(horiz) < 0.01) return;

      e.preventDefault();
      seekAnim = null;
      if (layout.period > 0) {
        layout.scrollX = (((layout.scrollX - horiz) % layout.period) + layout.period) % layout.period;
      }
    },
    { passive: false },
  );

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

  function smoothstep(edge0, edge1, x) {
    const k = Math.max(0, Math.min(1, (x - edge0) / (edge1 - edge0)));
    return k * k * (3 - 2 * k);
  }

  function buildActiveWaveSources(ctrl, now, cellW, subH) {
    const { edges, ripples } = ctrl;
    const L = edges.innerLeft;
    const R = edges.innerRight;
    const T = edges.innerTop;
    const B = edges.innerBottom;

    const speed = 440;
    const originRadius = Math.max(cellW, subH) * 0.8;
    const ringHalfWidth = Math.max(cellW, subH) * 1.05;

    const sources = [];

    for (let i = ripples.length - 1; i >= 0; i--) {
      const rp = ripples[i];
      const age = (now - rp.start) * 0.001;
      const radiusPx = originRadius + age * speed;

      const maxDx = Math.max(Math.abs(rp.x - L), Math.abs(rp.x - R));
      const maxDy = Math.max(Math.abs(rp.y - T), Math.abs(rp.y - B));
      const maxCornerDist = Math.hypot(maxDx, maxDy);

      const amp = (1 / Math.sqrt(1 + radiusPx / 260)) * Math.exp(-age * 0.34);
      if (radiusPx - ringHalfWidth > maxCornerDist || amp < 0.008) {
        ripples.splice(i, 1);
        continue;
      }

      sources.push({
        x: rp.x,
        y: rp.y,
        radiusPx,
        amp,
        isPrimary: age > 0.025,
        col: rp.col,
        subRow: rp.subRow,
      });
    }

    return { sources, ringHalfWidth };
  }

  function computeEdgeColor(ctrl, mx, my, t, waveData, pal, baseRgb, phaseShift) {
    const { pointer } = ctrl;
    const { sources: waveSources, ringHalfWidth } = waveData;
    const edgeProxRadius = Math.max(layout.cellH * 6.0, 145);
    const bandEdge = ringHalfWidth * 1.15;
    let intensity = 0;

    if (pointer.strength > 0.005) {
      const d = Math.hypot(mx - pointer.x, my - pointer.y);
      if (d < edgeProxRadius) {
        const prox = smoothstep(edgeProxRadius, 0, d);
        intensity = Math.max(intensity, Math.min(1, Math.pow(prox, 0.65) * 1.25 * pointer.strength));
      }
    }

    for (let s = 0; s < waveSources.length; s++) {
      const ws = waveSources[s];
      const circD = Math.hypot(mx - ws.x, my - ws.y);
      const diff = Math.abs(circD - ws.radiusPx);
      if (diff < bandEdge) {
        const edgeSharp = diff < bandEdge * 0.72 ? 1 : smoothstep(bandEdge, bandEdge * 0.72, diff);
        intensity = Math.max(intensity, Math.min(1, edgeSharp * ws.amp * 1.55));
      }
    }

    const [baseR, baseG, baseB] = baseRgb;
    if (intensity <= 0.008) {
      return { css: `rgb(${baseR}, ${baseG}, ${baseB})`, intensity: 0 };
    }

    const [cr, cg, cb] = fluidColor(
      mx,
      my,
      t,
      pointer.x,
      pointer.y,
      pointer.vx,
      pointer.vy,
      pal,
      phaseShift,
    );

    return {
      css: `rgb(${Math.round(baseR + (cr - baseR) * intensity)}, ${Math.round(
        baseG + (cg - baseG) * intensity,
      )}, ${Math.round(baseB + (cb - baseB) * intensity)})`,
      intensity,
    };
  }

  function drawUniformEdge(ctrl, horizontal, fixedPos, start, end, thickness, t, waveData, pal, baseRgb, phaseShift) {
    const len = end - start;
    if (len <= 0) return;

    const { ctx } = ctrl;
    const step = 4;
    for (let pos = start; pos < end; pos += step) {
      const segLen = Math.min(step, end - pos);
      const mx = horizontal ? pos + segLen * 0.5 : fixedPos + thickness * 0.5;
      const my = horizontal ? fixedPos + thickness * 0.5 : pos + segLen * 0.5;

      ctx.fillStyle = computeEdgeColor(ctrl, mx, my, t, waveData, pal, baseRgb, phaseShift).css;

      if (horizontal) {
        ctx.fillRect(pos, fixedPos, segLen, thickness);
      } else {
        ctx.fillRect(fixedPos, pos, thickness, segLen);
      }
    }
  }

  function drawBadgeEdgeBackground(ctrl, t, waveData, pal, baseRgb, phaseShift) {
    const { edges, ctx, badgeEl } = ctrl;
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
      const res = computeEdgeColor(ctrl, mx, edges.badgeMidY, t, waveData, pal, baseRgb, phaseShift);
      if (res.intensity > maxIntensity) maxIntensity = res.intensity;
      ctx.fillStyle = res.css;
      ctx.fillRect(pos, top, segLen, height);
    }

    const brightFactor = Math.max(ctrl.activeLevel, maxIntensity);
    const t0 = themeColors.text;
    const t1 = themeColors.bg;
    badgeEl.style.color = `rgb(${Math.round(t0[0] + (t1[0] - t0[0]) * brightFactor)}, ${Math.round(
      t0[1] + (t1[1] - t0[1]) * brightFactor,
    )}, ${Math.round(t0[2] + (t1[2] - t0[2]) * brightFactor)})`;
  }

  function updateTextGradient(ctrl) {
    const { charItems, cols, subRows, cursorAlpha, rippleAlpha, cellR, cellG, cellB } = ctrl;
    const contrastInk = themeColors.accentInk;

    for (let i = 0; i < charItems.length; i++) {
      const item = charItems[i];
      let a = 0;
      let ra = 0;
      let cr = 0;
      let cg = 0;
      let cb = 0;

      const cStart = item.isTitle ? Math.max(0, item.col - 1) : item.col;
      const srStart = item.isTitle ? Math.max(0, (item.row - 1) * 3) : item.row * 3;
      const srEnd = Math.min(subRows - 1, item.row * 3 + 2);

      for (let sr = srStart; sr <= srEnd; sr++) {
        for (let cc = cStart; cc <= item.col; cc++) {
          const k = sr * cols + cc;
          const ca = cursorAlpha[k] || 0;
          const cra = rippleAlpha[k] || 0;
          const comb = Math.max(ca, cra);
          if (comb > a) {
            a = comb;
            cr = cellR[k];
            cg = cellG[k];
            cb = cellB[k];
          }
          if (cra > ra) ra = cra;
        }
      }

      if (a <= 0.005) {
        if (item.wasLit) {
          item.el.style.color = "";
          item.wasLit = false;
        }
        continue;
      }

      item.wasLit = true;
      const [rr0, rg0, rb0] = item.rest;
      const tintAmt = Math.min(1, Math.max(a * 2.2, ra * 2.5));
      const tr = rr0 + (cr - rr0) * tintAmt;
      const tg = rg0 + (cg - rg0) * tintAmt;
      const tb = rb0 + (cb - rb0) * tintAmt;

      const contrastAmt = smoothstep(0.32, 0.56, ra);

      item.el.style.color = `rgb(${Math.round(tr + (contrastInk[0] - tr) * contrastAmt)}, ${Math.round(
        tg + (contrastInk[1] - tg) * contrastAmt,
      )}, ${Math.round(tb + (contrastInk[2] - tb) * contrastAmt)})`;
    }
  }

  function renderBox(ctrl, now, t, dt) {
    const boxRect = ctrl.boxEl.getBoundingClientRect();

    if (boxRect.right < -24 || boxRect.left > layout.vpW + 24) {
      return;
    }

    const targetActive =
      (activeTargetKey === "hero" && ctrl.colorIndex === null) ||
      (typeof activeTargetKey === "number" && ctrl.colorIndex === activeTargetKey)
        ? 1
        : 0;
    ctrl.activeLevel += (targetActive - ctrl.activeLevel) * (1 - Math.exp(-dt * 12));

    const { cellW, subH } = layout;
    const { ctx, edges, dpr, w, h, cols, subRows, pointer, cursorAlpha, rippleAlpha, cellR, cellG, cellB } =
      ctrl;

    const pal = themeColors.watercolorPalette;
    const wallPal = themeColors.wallPalette;
    const phaseShift = ctrl.colorIndex === null ? 0 : ctrl.colorIndex * 0.9;

    const idleRgb = ctrl.colorIndex === null ? themeColors.heroBorderIdle : themeColors.blockIdleBorder;
    const activeRgb = ctrl.colorIndex === null ? themeColors.text : themeColors.accent;

    const baseRgb = [
      Math.round(idleRgb[0] + (activeRgb[0] - idleRgb[0]) * ctrl.activeLevel),
      Math.round(idleRgb[1] + (activeRgb[1] - idleRgb[1]) * ctrl.activeLevel),
      Math.round(idleRgb[2] + (activeRgb[2] - idleRgb[2]) * ctrl.activeLevel),
    ];

    const localTargetX = globalCursor.clientX - boxRect.left;
    const localTargetY = globalCursor.clientY - boxRect.top;
    const isInsideBlock =
      globalCursor.active &&
      localTargetX >= 0 &&
      localTargetX <= w &&
      localTargetY >= 0 &&
      localTargetY <= h;

    if (isInsideBlock) {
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

    pointer.strength += ((isInsideBlock ? 1 : 0) - pointer.strength) * (1 - Math.exp(-dt * 12));

    const waveData = buildActiveWaveSources(ctrl, now, cellW, subH);
    const { sources: waveSources, ringHalfWidth } = waveData;

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);

    ctx.save();
    ctx.beginPath();
    ctx.rect(
      edges.innerLeft,
      edges.innerTop,
      Math.max(0, edges.innerRight - edges.innerLeft),
      Math.max(0, edges.innerBottom - edges.innerTop),
    );
    ctx.clip();

    const cursorRadius = Math.max(subH * 7.5, 66);
    const cursorAttack = 1 - Math.exp(-dt * 14);
    const cursorDecay = 1 - Math.exp(-dt * 4.2);
    const colorBlend = 1 - Math.exp(-dt * 14);

    for (let sr = 0; sr < subRows; sr++) {
      const y0 = Math.round(edges.innerTop + sr * subH);
      const y1 = Math.round(edges.innerTop + (sr + 1) * subH);
      const cy = (y0 + y1) * 0.5;
      const sh = y1 - y0;
      const rowOffset = sr * cols;

      for (let c = 0; c < cols; c++) {
        const x0 = Math.round(edges.innerLeft + c * cellW);
        const x1 = Math.round(edges.innerLeft + (c + 1) * cellW);
        const cx = (x0 + x1) * 0.5;
        const cw = x1 - x0;
        const idx = rowOffset + c;

        let targetCursor = 0;
        let targetRipple = 0;
        const grain = paperGrain(c, sr);

        if (isInsideBlock && pointer.strength > 0.005) {
          const dist = Math.hypot(cx - pointer.x, cy - pointer.y);
          if (dist < cursorRadius + 18) {
            const warp = fluidWarp(cx, cy, t) * (cellW * 0.9);
            const eff = Math.max(0, dist + warp);
            if (eff < cursorRadius) {
              const n = 1 - eff / cursorRadius;
              const wetRim = Math.sin(n * Math.PI) * 0.025;
              const wash =
                (0.09 * Math.pow(n, 1.35) + 0.07 * Math.pow(n, 2.2) + wetRim) * grain;
              targetCursor = Math.max(targetCursor, wash * pointer.strength);
            }
          }
        }

        for (let s = 0; s < waveSources.length; s++) {
          const ws = waveSources[s];
          if (ws.isPrimary && c === ws.col && sr === ws.subRow) continue;

          const circDist = Math.hypot(cx - ws.x, cy - ws.y);
          const delta = Math.abs(circDist - ws.radiusPx);
          if (delta < ringHalfWidth) {
            const sharpEdge =
              delta < ringHalfWidth * 0.72
                ? 1
                : smoothstep(ringHalfWidth, ringHalfWidth * 0.72, delta);
            targetRipple = Math.max(targetRipple, Math.min(0.68, sharpEdge * ws.amp * 0.68));
          }
        }

        let curC = cursorAlpha[idx];
        const cRate = targetCursor > curC ? cursorAttack : cursorDecay;
        curC += (targetCursor - curC) * cRate;
        if (curC < 0.003 && targetCursor === 0) curC = 0;
        cursorAlpha[idx] = curC;
        rippleAlpha[idx] = targetRipple;

        const curA = Math.max(curC, targetRipple);
        if (curA > 0.004) {
          const useRipplePal = targetRipple >= curC;
          const [tr, tg, tb] = fluidColor(
            cx,
            cy,
            t,
            pointer.x,
            pointer.y,
            pointer.vx,
            pointer.vy,
            useRipplePal ? wallPal : pal,
            phaseShift,
          );
          if (useRipplePal || curC < 0.015) {
            cellR[idx] = tr;
            cellG[idx] = tg;
            cellB[idx] = tb;
          } else {
            cellR[idx] += (tr - cellR[idx]) * colorBlend;
            cellG[idx] += (tg - cellG[idx]) * colorBlend;
            cellB[idx] += (tb - cellB[idx]) * colorBlend;
          }

          ctx.fillStyle = `rgba(${Math.round(cellR[idx])}, ${Math.round(cellG[idx])}, ${Math.round(
            cellB[idx],
          )}, ${curA})`;
          ctx.fillRect(x0, y0, cw, sh);
        }
      }
    }

    ctx.restore();

    const sw = edges.strokeW;
    drawUniformEdge(ctrl, true, edges.top, edges.left, edges.right + sw, sw, t, waveData, wallPal, baseRgb, phaseShift);
    drawUniformEdge(ctrl, true, edges.bottom, edges.left, edges.right + sw, sw, t, waveData, wallPal, baseRgb, phaseShift);
    drawUniformEdge(ctrl, false, edges.left, edges.top, edges.bottom + sw, sw, t, waveData, wallPal, baseRgb, phaseShift);
    drawUniformEdge(ctrl, false, edges.right, edges.top, edges.bottom + sw, sw, t, waveData, wallPal, baseRgb, phaseShift);

    drawBadgeEdgeBackground(ctrl, t, waveData, wallPal, baseRgb, phaseShift);
    updateTextGradient(ctrl);
  }

  let lastNow = performance.now();
  const SCROLL_SPEED = 48;

  function frame(now) {
    const dt = Math.min(0.05, Math.max(0.001, (now - lastNow) * 0.001));
    lastNow = now;

    if (window.innerWidth !== layout.vpW || window.innerHeight !== layout.vpH) {
      resize();
    }

    if (layout.period > 0) {
      if (seekAnim) {
        const u = Math.min(1, (now - seekAnim.startTime) / seekAnim.duration);
        const eased = 1 - Math.pow(1 - u, 3);
        layout.scrollX = (seekAnim.startScrollX + seekAnim.delta * eased) % layout.period;
        if (u >= 1) {
          seekAnim = null;
        }
      } else {
        layout.scrollX = (layout.scrollX + SCROLL_SPEED * dt) % layout.period;
      }
      marqueeTrack.style.transform = `translate3d(${layout.scrollX - layout.period}px, 0, 0)`;
    }

    const t = now * 0.001;
    for (let b = 0; b < controls.length; b++) {
      renderBox(controls[b], now, t, dt);
    }

    window.requestAnimationFrame(frame);
  }

  window.addEventListener("resize", resize);
  window.addEventListener("load", resize);
  if (document.fonts && document.fonts.ready) {
    document.fonts.ready.then(resize);
  }
  document.addEventListener("cms-face-change", () => {
    refreshThemeColors();
    resize();
  });

  if (window.matchMedia) {
    const mq = window.matchMedia("(prefers-color-scheme: light)");
    if (mq.addEventListener) {
      mq.addEventListener("change", () => {
        if (!document.documentElement.hasAttribute("data-face")) {
          refreshThemeColors();
          resize();
        }
      });
    }
  }

  resize();
  window.requestAnimationFrame(frame);
})();
