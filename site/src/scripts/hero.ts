type Pt = [number, number];

const W = 640;
const H = 560;

const PATH: Pt[] = [
  [188, 128],
  [226, 128],
  [262, 152],
  [262, 270],
  [300, 300],
  [346, 300],
  [346, 236],
  [414, 236],
  [450, 262],
  [450, 304],
  [500, 304],
  [500, 350],
];

const segLen: number[] = [];
let totalLen = 0;
for (let i = 1; i < PATH.length; i++) {
  const len = Math.hypot(PATH[i][0] - PATH[i - 1][0], PATH[i][1] - PATH[i - 1][1]);
  segLen.push(len);
  totalLen += len;
}

const pointAt = (d: number): Pt => {
  let rest = Math.max(0, Math.min(totalLen, d));
  for (let i = 1; i < PATH.length; i++) {
    const len = segLen[i - 1];
    if (rest <= len) {
      const t = len === 0 ? 0 : rest / len;
      return [PATH[i - 1][0] + (PATH[i][0] - PATH[i - 1][0]) * t, PATH[i - 1][1] + (PATH[i][1] - PATH[i - 1][1]) * t];
    }
    rest -= len;
  }
  return PATH[PATH.length - 1];
};

const rgba = (hex: string, a: number) => {
  const h = hex.replace('#', '');
  const n = parseInt(h.length === 3 ? h.split('').map((c) => c + c).join('') : h, 16);
  return `rgba(${(n >> 16) & 255},${(n >> 8) & 255},${n & 255},${a})`;
};

export function initHeroInstrument() {
  const host = document.querySelector<HTMLElement>('[data-hero-instrument]');
  const frame = host?.querySelector<HTMLElement>('.hero-inst__frame');
  const canvas = host?.querySelector<HTMLCanvasElement>('[data-hero-canvas]');
  if (!host || !frame || !canvas) return;

  const reduce = window.matchMedia('(prefers-reduced-motion: reduce)');
  if (reduce.matches) return;
  const ctx = canvas.getContext('2d', { alpha: false });
  if (!ctx) return;

  const read = (name: string, fallback: string) => {
    const value = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
    return value || fallback;
  };
  const COL = {
    ink: read('--cy-ink', '#070A0F'),
    chalk: read('--cy-chalk', '#E9EEF0'),
    cobalt: read('--cy-field', '#1D46E6'),
    cobaltText: read('--cy-cobalt-text', '#7089FF'),
    steel: read('--cy-steel', '#8C9AAA'),
    oxide: read('--cy-oxide-text', '#FF7F93'),
    surface: read('--cy-surface-1', '#0D121B'),
  };
  const font = (weight: number, size: number) => `${weight} ${size}px "IBM Plex Mono", ui-monospace, monospace`;

  let dpr = Math.min(window.devicePixelRatio || 1, 1.5);
  let cssW = frame.clientWidth || 560;
  let cssH = Math.round((cssW * H) / W);
  const still = document.createElement('canvas');
  const sctx = still.getContext('2d');
  if (!sctx) return;

  const nodeAnalysis = (c: CanvasRenderingContext2D) => {
    c.beginPath();
    c.moveTo(262, 106);
    c.lineTo(306, 150);
    c.lineTo(262, 194);
    c.lineTo(218, 150);
    c.closePath();
  };
  const nodeCode = (c: CanvasRenderingContext2D) => {
    c.beginPath();
    c.rect(206, 246, 108, 68);
  };
  const nodeLink = (c: CanvasRenderingContext2D) => {
    c.beginPath();
    c.moveTo(414, 200);
    c.lineTo(450, 218);
    c.lineTo(450, 254);
    c.lineTo(414, 272);
    c.lineTo(378, 254);
    c.lineTo(378, 218);
    c.closePath();
  };
  const nodeBinary = (c: CanvasRenderingContext2D) => {
    c.beginPath();
    c.rect(438, 350, 152, 80);
  };

  const drawStatic = () => {
    still.width = Math.max(1, Math.round(cssW * dpr));
    still.height = Math.max(1, Math.round(cssH * dpr));
    const s = (cssW * dpr) / W;
    sctx.setTransform(s, 0, 0, s, 0, 0);
    sctx.fillStyle = COL.ink;
    sctx.fillRect(0, 0, W, H);

    // Drafting grid: minor every 20, major every 100.
    sctx.lineWidth = 1;
    for (let i = 0; i <= W / 20; i++) {
      const x = i * 20 + 0.5;
      sctx.strokeStyle = rgba(COL.chalk, i % 5 === 0 ? 0.1 : 0.045);
      sctx.beginPath();
      sctx.moveTo(x, 0);
      sctx.lineTo(x, H);
      sctx.stroke();
    }
    for (let i = 0; i <= H / 20; i++) {
      const y = i * 20 + 0.5;
      sctx.strokeStyle = rgba(COL.chalk, i % 5 === 0 ? 0.1 : 0.045);
      sctx.beginPath();
      sctx.moveTo(0, y);
      sctx.lineTo(W, y);
      sctx.stroke();
    }

    // Corner registration crosses.
    sctx.strokeStyle = rgba(COL.chalk, 0.5);
    for (const [cx, cy] of [
      [24, 30],
      [616, 30],
      [24, 530],
      [616, 530],
    ]) {
      sctx.beginPath();
      sctx.moveTo(cx - 10, cy);
      sctx.lineTo(cx + 10, cy);
      sctx.moveTo(cx, cy - 10);
      sctx.lineTo(cx, cy + 10);
      sctx.stroke();
    }

    // Guide circles.
    sctx.strokeStyle = rgba(COL.chalk, 0.18);
    sctx.setLineDash([3, 7]);
    sctx.beginPath();
    sctx.arc(320, 280, 176, 0, Math.PI * 2);
    sctx.stroke();
    sctx.setLineDash([]);
    sctx.strokeStyle = rgba(COL.chalk, 0.13);
    sctx.beginPath();
    sctx.arc(320, 280, 128, 0, Math.PI * 2);
    sctx.stroke();

    // Ruler ticks along the top.
    sctx.strokeStyle = rgba(COL.chalk, 0.3);
    sctx.beginPath();
    for (let x = 40, i = 0; x <= 600; x += 14, i++) {
      sctx.moveTo(x, 64);
      sctx.lineTo(x, i % 5 === 0 ? 56 : 60);
    }
    sctx.stroke();

    // Dimension line.
    sctx.beginPath();
    sctx.moveTo(56, 486);
    sctx.lineTo(588, 486);
    for (const x of [56, 188, 320, 452, 588]) {
      sctx.moveTo(x, 480);
      sctx.lineTo(x, 492);
    }
    sctx.stroke();

    // Static annotations.
    sctx.fillStyle = COL.steel;
    sctx.font = font(500, 10);
    sctx.textAlign = 'left';
    sctx.fillText('FIG. 01 / COMPILER INSTRUMENT', 46, 44);
    sctx.textAlign = 'right';
    sctx.fillText('SCALE 1:1', 594, 44);
    sctx.textAlign = 'left';
    sctx.fillText('0 VM · 1 BINARY', 46, 534);
    sctx.textAlign = 'right';
    sctx.fillText('NATIVE CODE', 594, 534);
    sctx.textAlign = 'center';
    sctx.fillText('SOURCE TO NATIVE · ONE PASS', 320, 478);
    sctx.fillStyle = rgba(COL.chalk, 0.82);
    sctx.textAlign = 'left';
    sctx.fillText('SOURCE', 56, 84);
    sctx.fillText('NATIVE CODE', 206, 236);
    sctx.textAlign = 'center';
    sctx.fillText('ANALYSIS', 262, 98);
    sctx.fillText('LINK', 414, 292);
    sctx.textAlign = 'left';
    sctx.fillText('BINARY', 438, 340);
    sctx.textAlign = 'center';
    sctx.fillText('C RUNTIME LINKED IN', 514, 467);
    sctx.textAlign = 'left';
    sctx.fillText('wordcount', 514, 422);

    // Static faint route.
    sctx.strokeStyle = rgba(COL.cobaltText, 0.4);
    sctx.lineWidth = 1.2;
    sctx.beginPath();
    sctx.moveTo(PATH[0][0], PATH[0][1]);
    for (let i = 1; i < PATH.length; i++) sctx.lineTo(PATH[i][0], PATH[i][1]);
    sctx.stroke();

    // Source sheet.
    sctx.fillStyle = COL.surface;
    sctx.strokeStyle = rgba(COL.chalk, 0.38);
    sctx.lineWidth = 1.2;
    sctx.beginPath();
    sctx.moveTo(56, 96);
    sctx.lineTo(168, 96);
    sctx.lineTo(188, 116);
    sctx.lineTo(188, 246);
    sctx.lineTo(56, 246);
    sctx.closePath();
    sctx.fill();
    sctx.stroke();
    sctx.beginPath();
    sctx.moveTo(168, 96);
    sctx.lineTo(168, 116);
    sctx.lineTo(188, 116);
    sctx.stroke();
    const lines = [42, 70, 54, 62, 38, 72, 46];
    for (let i = 0; i < lines.length; i++) {
      const x = i === 3 || i === 4 ? 80 : 68;
      sctx.fillStyle = rgba(COL.cobaltText, [0.62, 0.9, 0.72, 0.6, 0.55, 0.74, 0.6][i]);
      sctx.fillRect(x, 116 + i * 16, lines[i], 3);
    }

    // Nodes in their idle state.
    sctx.fillStyle = rgba(COL.cobalt, 0.14);
    sctx.strokeStyle = rgba(COL.cobaltText, 0.85);
    sctx.lineWidth = 1.4;
    nodeAnalysis(sctx);
    sctx.fill();
    sctx.stroke();
    sctx.strokeStyle = rgba(COL.chalk, 0.6);
    sctx.lineWidth = 1.6;
    sctx.beginPath();
    sctx.moveTo(254, 150);
    sctx.lineTo(260, 156);
    sctx.lineTo(271, 144);
    sctx.stroke();

    sctx.fillStyle = COL.surface;
    sctx.strokeStyle = rgba(COL.cobaltText, 0.85);
    sctx.lineWidth = 1.4;
    nodeCode(sctx);
    sctx.fill();
    sctx.stroke();
    const codeLines = [46, 68, 58, 34];
    for (let i = 0; i < codeLines.length; i++) {
      sctx.fillStyle = rgba(COL.chalk, 0.4 - i * 0.03);
      sctx.fillRect(222, 262 + i * 12, codeLines[i], 4);
    }

    sctx.fillStyle = COL.surface;
    sctx.strokeStyle = rgba(COL.cobaltText, 0.85);
    nodeLink(sctx);
    sctx.fill();
    sctx.stroke();
    sctx.strokeStyle = rgba(COL.chalk, 0.55);
    sctx.lineWidth = 1.6;
    sctx.beginPath();
    sctx.arc(407, 236, 6, 0, Math.PI * 2);
    sctx.moveTo(418, 236);
    sctx.lineTo(427, 236);
    sctx.stroke();

    sctx.fillStyle = rgba(COL.cobalt, 0.15);
    sctx.strokeStyle = rgba(COL.cobaltText, 0.85);
    sctx.lineWidth = 1.4;
    nodeBinary(sctx);
    sctx.fill();
    sctx.stroke();

    sctx.fillStyle = COL.chalk;
    sctx.font = '400 26px "Anton", Impact, sans-serif';
    sctx.textAlign = 'center';
    sctx.textBaseline = 'middle';
    sctx.fillText('./wordcount', 514, 394);
    sctx.textBaseline = 'alphabetic';

    // Runtime plate + arrow.
    sctx.fillStyle = COL.surface;
    sctx.strokeStyle = rgba(COL.chalk, 0.32);
    sctx.lineWidth = 1;
    sctx.beginPath();
    sctx.rect(438, 446, 152, 34);
    sctx.fill();
    sctx.stroke();
    sctx.strokeStyle = rgba(COL.cobaltText, 0.7);
    sctx.beginPath();
    sctx.moveTo(514, 446);
    sctx.lineTo(514, 434);
    sctx.moveTo(509, 439);
    sctx.lineTo(514, 433);
    sctx.lineTo(519, 439);
    sctx.stroke();
  };

  let lastElapsed = 0;
  let pointerX = 0;
  let pointerY = 0;

  const draw = (elapsed: number, px: number, py: number) => {
    const s = (cssW * dpr) / W;
    ctx.setTransform(s, 0, 0, s, px * 8 * s, py * 6 * s);
    ctx.drawImage(still, 0, 0, W, H);

    const cycle = 5200;
    const t = (elapsed % cycle) / cycle;
    const progress = Math.min(1, t / 0.82);
    const activeAt = (at: number) => {
      const diff = progress - at;
      return diff >= 0 && diff < 0.34 ? 1 - diff / 0.34 : 0;
    };
    const aAnalysis = activeAt(0.2);
    const aCode = activeAt(0.5);
    const aLink = activeAt(0.76);
    const aBin = activeAt(0.97);

    // Slow rotating arc.
    ctx.save();
    ctx.translate(320, 280);
    ctx.rotate(elapsed * 0.00005);
    ctx.strokeStyle = rgba(COL.chalk, 0.2);
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.arc(0, 0, 152, 0.15, Math.PI * 0.62);
    ctx.stroke();
    ctx.restore();

    // Travelled path.
    const d = progress * totalLen;
    ctx.strokeStyle = COL.cobaltText;
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(PATH[0][0], PATH[0][1]);
    let rest = d;
    for (let i = 1; i < PATH.length; i++) {
      const len = segLen[i - 1];
      if (rest <= len) {
        const t2 = len === 0 ? 0 : rest / len;
        ctx.lineTo(
          PATH[i - 1][0] + (PATH[i][0] - PATH[i - 1][0]) * t2,
          PATH[i - 1][1] + (PATH[i][1] - PATH[i - 1][1]) * t2,
        );
        break;
      }
      ctx.lineTo(PATH[i][0], PATH[i][1]);
      rest -= len;
    }
    ctx.stroke();

    // Active node highlights.
    ctx.lineWidth = 1.4;
    if (aAnalysis > 0.02) {
      nodeAnalysis(ctx);
      ctx.fillStyle = rgba(COL.cobalt, 0.12 + aAnalysis * 0.22);
      ctx.fill();
      ctx.strokeStyle = COL.chalk;
      ctx.stroke();
      ctx.fillStyle = rgba(COL.chalk, 0.9);
      ctx.beginPath();
      ctx.arc(262, 150, 3 + aAnalysis * 4, 0, Math.PI * 2);
      ctx.fill();
    }
    if (aCode > 0.02) {
      nodeCode(ctx);
      ctx.fillStyle = rgba(COL.cobalt, aCode * 0.3);
      ctx.fill();
      ctx.strokeStyle = COL.chalk;
      ctx.stroke();
      const flat = Math.floor(elapsed / 180) % 4;
      ctx.fillStyle = COL.chalk;
      ctx.fillRect(222, 262 + flat * 12, [46, 68, 58, 34][flat], 4);
    }
    if (aLink > 0.02) {
      nodeLink(ctx);
      ctx.fillStyle = rgba(COL.cobalt, aLink * 0.28);
      ctx.fill();
      ctx.strokeStyle = COL.chalk;
      ctx.stroke();
    }
    if (aBin > 0.02) {
      nodeBinary(ctx);
      ctx.fillStyle = rgba(COL.cobalt, aBin * 0.35);
      ctx.fill();
      ctx.strokeStyle = COL.chalk;
      ctx.stroke();
      ctx.strokeStyle = rgba(COL.oxide, aBin * 0.9);
      ctx.lineWidth = 1.5;
      ctx.beginPath();
      ctx.arc(514, 394, 18 + (1 - aBin) * 28, 0, Math.PI * 2);
      ctx.stroke();
      ctx.fillStyle = COL.oxide;
      ctx.beginPath();
      ctx.arc(580, 362, 3, 0, Math.PI * 2);
      ctx.fill();
    }

    // Packet.
    if (progress < 1) {
      const [hx, hy] = pointAt(d);
      ctx.fillStyle = COL.cobaltText;
      ctx.beginPath();
      ctx.arc(hx, hy, 6, 0, Math.PI * 2);
      ctx.fill();
      ctx.fillStyle = COL.chalk;
      ctx.beginPath();
      ctx.arc(hx, hy, 2, 0, Math.PI * 2);
      ctx.fill();
    }
  };

  const resize = () => {
    cssW = frame.clientWidth || 560;
    cssH = Math.round((cssW * H) / W);
    dpr = Math.min(window.devicePixelRatio || 1, 1.5);
    canvas.width = Math.round(cssW * dpr);
    canvas.height = Math.round(cssH * dpr);
    canvas.style.height = `${cssH}px`;
    drawStatic();
    draw(lastElapsed, pointerX, pointerY);
  };

  host.addEventListener('pointermove', (event) => {
    const rect = host.getBoundingClientRect();
    pointerX = Math.max(-1, Math.min(1, ((event.clientX - rect.left) / rect.width - 0.5) * 2));
    pointerY = Math.max(-1, Math.min(1, ((event.clientY - rect.top) / rect.height - 0.5) * 2));
  });
  host.addEventListener('pointerleave', () => {
    pointerX = 0;
    pointerY = 0;
  });

  let raf = 0;
  let inView = false;
  let start = 0;
  let sampled = 0;
  let lagged = 0;
  let lastFrame = 0;

  const loop = (time: number) => {
    raf = requestAnimationFrame(loop);
    if (!inView || document.hidden) {
      lastFrame = 0;
      return;
    }
    if (!start) start = time;
    lastElapsed = time - start;
    draw(lastElapsed, pointerX, pointerY);
    if (lastFrame && sampled < 90) {
      const dt = time - lastFrame;
      sampled += 1;
      if (dt > 26) lagged += 1;
      if (sampled === 90 && lagged > 24 && dpr > 1) {
        dpr = 1;
        resize();
      }
    }
    lastFrame = time;
  };

  const begin = () => {
    if (raf) return;
    raf = requestAnimationFrame(loop);
  };
  const end = () => {
    if (!raf) return;
    cancelAnimationFrame(raf);
    raf = 0;
  };

  const observer = new IntersectionObserver(
    (entries) => {
      inView = entries.some((entry) => entry.isIntersecting);
      if (inView) begin();
      else end();
    },
    { threshold: 0.05 },
  );
  observer.observe(frame);

  document.addEventListener('visibilitychange', () => {
    if (document.hidden) end();
    else if (inView) begin();
  });

  host.classList.add('is-live');
  resize();
  if ('ResizeObserver' in window) new ResizeObserver(resize).observe(frame);
  else window.addEventListener('resize', resize);

  reduce.addEventListener?.('change', () => {
    if (reduce.matches) {
      end();
      host.classList.remove('is-live');
    } else {
      host.classList.add('is-live');
      begin();
    }
  });
}
