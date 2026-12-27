import { animate, createTimeline, stagger } from 'animejs';
import Lenis from 'lenis';
import { initHeroInstrument } from './hero';

const reduceQuery = window.matchMedia('(prefers-reduced-motion: reduce)');
const fineQuery = window.matchMedia('(hover: hover) and (pointer: fine)');
const reduced = () => reduceQuery.matches;
const cssScrollTimeline = typeof CSS !== 'undefined' && CSS.supports('animation-timeline: scroll()');
const HEADER_OFFSET = 84;
let lenis: Lenis | null = null;

/* --------------------------------------------------------------------------
   Smooth scrolling (Lenis) on every route, only when motion is allowed.
   -------------------------------------------------------------------------- */
const initSmoothScroll = () => {
  if (reduced() || !('requestAnimationFrame' in window)) return;
  try {
    lenis = new Lenis({
      autoRaf: true,
      lerp: 0.12,
      smoothWheel: true,
      anchors: false,
      prevent: (node) =>
        !!node.closest?.(
          '[data-lenis-prevent], .site-docs-sidebar, .docs-search__results, .site-docs-rail-close, .tour, [data-tour-code]',
        ),
    });
  } catch {
    lenis = null;
  }
};

window.addEventListener('tandem:tour', (event) => {
  const open = (event as CustomEvent<{ open: boolean }>).detail?.open;
  if (open) lenis?.stop();
  else lenis?.start();
});

const scrollToTarget = (target: HTMLElement, hash?: string) => {
  const isMain = target.id === 'main';
  const offset = isMain ? 0 : -HEADER_OFFSET;
  if (hash) history.pushState(null, '', hash);
  if (lenis && !reduced()) {
    lenis.scrollTo(target, { offset, duration: 0.85 });
  } else {
    const top = target.getBoundingClientRect().top + window.scrollY + offset;
    window.scrollTo({ top, behavior: 'auto' });
  }
  target.setAttribute('tabindex', '-1');
  target.focus({ preventScroll: true });
};

const initInPageAnchors = () => {
  document.addEventListener('click', (event) => {
    const anchor = (event.target as Element | null)?.closest<HTMLAnchorElement>('a[href^="#"]');
    if (!anchor) return;
    const href = anchor.getAttribute('href') ?? '';
    if (href.length < 2) return;
    const id = decodeURIComponent(href.slice(1));
    const target = document.getElementById(id);
    if (!target) return;
    event.preventDefault();
    const isHeadingAnchor = anchor.hasAttribute('data-heading-anchor');
    scrollToTarget(target, href);
    if (isHeadingAnchor) {
      const url = `${location.origin}${location.pathname}${href}`;
      copyText(url).then((ok) => {
        showToast(ok ? 'Link copied' : 'Link is in the address bar');
        anchor.classList.add('is-copied');
        window.setTimeout(() => anchor.classList.remove('is-copied'), 1400);
      });
    }
  });

  if (location.hash) {
    const target = document.getElementById(decodeURIComponent(location.hash.slice(1)));
    if (target) window.setTimeout(() => scrollToTarget(target), 30);
  }
};

/* --------------------------------------------------------------------------
   Clipboard + toast
   -------------------------------------------------------------------------- */
const copyText = async (text: string) => {
  try {
    await navigator.clipboard.writeText(text);
    return true;
  } catch {
    const area = document.createElement('textarea');
    area.value = text;
    area.setAttribute('readonly', '');
    area.style.position = 'fixed';
    area.style.opacity = '0';
    document.body.appendChild(area);
    area.select();
    const ok = document.execCommand('copy');
    area.remove();
    return ok;
  }
};

let toastEl: HTMLElement | null = null;
let toastTimer = 0;
const showToast = (message: string) => {
  if (!toastEl) {
    toastEl = document.createElement('div');
    toastEl.className = 'site-toast';
    toastEl.setAttribute('role', 'status');
    toastEl.setAttribute('aria-live', 'polite');
    document.body.appendChild(toastEl);
  }
  toastEl.textContent = message;
  toastEl.classList.add('is-visible');
  window.clearTimeout(toastTimer);
  toastTimer = window.setTimeout(() => toastEl?.classList.remove('is-visible'), 1800);
};

/* --------------------------------------------------------------------------
   Custom cursor: a CAD crosshair with a coordinate readout.
   -------------------------------------------------------------------------- */
const initCursor = () => {
  if (!document.documentElement.classList.contains('has-cursor') || reduced()) return;
  const root = document.querySelector<HTMLElement>('[data-cursor]');
  if (!root) return;
  const ring = root.querySelector<HTMLElement>('.site-cursor__ring');
  const labelEl = root.querySelector<HTMLElement>('[data-cursor-label]');
  const HOVER_SELECTOR = 'a, button, [role="button"], [data-cursor], summary, .cy-card--interactive, .tour-choice';
  let tx = -100;
  let ty = -100;
  let rx = -100;
  let ry = -100;
  let raf = 0;
  let visible = false;

  const write = () => {
    root.style.transform = `translate3d(${tx}px, ${ty}px, 0)`;
    if (ring) ring.style.transform = `translate3d(${rx - tx}px, ${ry - ty}px, 0)`;
  };

  const loop = () => {
    raf = requestAnimationFrame(loop);
    if (document.hidden) return;
    rx += (tx - rx) * 0.2;
    ry += (ty - ry) * 0.2;
    if (ring) ring.style.transform = `translate3d(${rx - tx}px, ${ry - ty}px, 0)`;
  };

  window.addEventListener(
    'pointermove',
    (event) => {
      if (event.pointerType !== 'mouse') return;
      tx = event.clientX;
      ty = event.clientY;
      write();
      if (!visible) {
        visible = true;
        root.classList.add('is-visible');
        rx = tx;
        ry = ty;
      }
    },
    { passive: true },
  );
  document.addEventListener('pointerleave', () => {
    visible = false;
    root.classList.remove('is-visible');
  });
  window.addEventListener('pointerdown', () => root.classList.add('is-down'));
  window.addEventListener('pointerup', () => root.classList.remove('is-down'));

  document.addEventListener('pointerover', (event) => {
    const target = event.target as Element | null;
    const hit = target?.closest<HTMLElement>(HOVER_SELECTOR);
    if (hit) {
      root.classList.add('is-hover');
      root.classList.toggle('is-text', /^(INPUT|TEXTAREA|SELECT)$/.test(hit.tagName));
      const custom = hit.dataset.cursor;
      if (labelEl) labelEl.textContent = custom ?? (hit.tagName === 'BUTTON' ? 'CLICK' : hit.dataset.cursor === undefined && hit.tagName === 'A' ? 'OPEN' : '');
    } else {
      root.classList.remove('is-hover', 'is-text');
      if (labelEl) labelEl.textContent = '';
    }
  });

  raf = requestAnimationFrame(loop);
  reduceQuery.addEventListener?.('change', () => {
    if (reduced()) {
      cancelAnimationFrame(raf);
      root.classList.remove('is-visible');
    }
  });
};

/* --------------------------------------------------------------------------
   Scroll progress ruler in the header + section reveal choreography
   -------------------------------------------------------------------------- */
const initScrollProgress = () => {
  const bar = document.querySelector<HTMLElement>('[data-scroll-progress]');
  if (!bar || (cssScrollTimeline && !reduced())) return;
  let queued = false;
  let max = 0;
  const measure = () => {
    max = document.documentElement.scrollHeight - window.innerHeight;
  };
  const paint = () => {
    queued = false;
    const p = max > 0 ? Math.min(1, Math.max(0, window.scrollY / max)) : 0;
    bar.style.transform = `scaleX(${p.toFixed(4)})`;
  };
  const queue = () => {
    if (queued) return;
    queued = true;
    requestAnimationFrame(paint);
  };
  window.addEventListener('scroll', queue, { passive: true });
  window.addEventListener('resize', () => {
    measure();
    queue();
  });
  window.addEventListener('load', () => {
    measure();
    queue();
  });
  document.fonts?.ready.then(() => {
    measure();
    queue();
  });
  measure();
  paint();
};

const initReveals = () => {
  const revealEls = [...document.querySelectorAll<HTMLElement>('[data-reveal]')];
  revealEls.forEach((el) => {
    const siblings = el.parentElement ? [...el.parentElement.children].filter((c) => c.hasAttribute('data-reveal')) : [el];
    const index = siblings.indexOf(el);
    if (index > 0) el.style.setProperty('--reveal-delay', `${Math.min(index, 6) * 70}ms`);
  });
  if (!('IntersectionObserver' in window) || reduced()) {
    revealEls.forEach((el) => el.classList.add('is-in'));
    return;
  }
  const observer = new IntersectionObserver(
    (entries) => {
      for (const entry of entries) {
        if (!entry.isIntersecting) continue;
        entry.target.classList.add('is-in');
        observer.unobserve(entry.target);
      }
    },
    { rootMargin: '0px 0px -8% 0px', threshold: 0.08 },
  );
  revealEls.forEach((el) => observer.observe(el));

  const codeObserver = new IntersectionObserver(
    (entries) => {
      for (const entry of entries) {
        if (!entry.isIntersecting) continue;
        entry.target.classList.add('is-enter');
        codeObserver.unobserve(entry.target);
      }
    },
    { rootMargin: '0px 0px -4% 0px', threshold: 0.1 },
  );
  document.querySelectorAll<HTMLElement>('.cy-code, .site-pipeline, .site-three, .site-film').forEach((el) => codeObserver.observe(el));
};

/* --------------------------------------------------------------------------
   Hero entrance: kinetic title words + copy, after the tour if it is open
   -------------------------------------------------------------------------- */
const runHero = () => {
  const hero = document.querySelector<HTMLElement>('.site-hero');
  if (!hero) return;
  if (reduced()) {
    hero.classList.add('is-in');
    return;
  }
  const title = hero.querySelector<HTMLElement>('.site-hero__title');
  const words = [...hero.querySelectorAll<HTMLElement>('[data-hero-word]')];
  words.forEach((word, index) => word.style.setProperty('--word-delay', `${120 + index * 110}ms`));
  const items = [...hero.querySelectorAll<HTMLElement>('[data-hero-item]')];
  requestAnimationFrame(() => {
    requestAnimationFrame(() => {
      title?.classList.add('is-in');
      if (!items.length) return;
      const timeline = createTimeline({ defaults: { ease: 'outExpo', duration: 760 } });
      timeline.add(items, { opacity: [0, 1], translateY: [22, 0], delay: stagger(70) }, 180);
    });
  });
};

const initHero = () => {
  const hero = document.querySelector<HTMLElement>('.site-hero');
  if (!hero || reduced()) return;
  const pending = document.documentElement.classList.contains('tour-pending');
  if (pending) {
    window.addEventListener('tandem:tour', (event) => {
      if (!(event as CustomEvent<{ open: boolean }>).detail?.open) runHero();
    }, { once: true });
  } else {
    runHero();
  }
};

/* --------------------------------------------------------------------------
   Magnetic buttons
   -------------------------------------------------------------------------- */
const initMagnetic = () => {
  if (reduced() || !fineQuery.matches) return;
  document.querySelectorAll<HTMLElement>('[data-magnetic]').forEach((el) => {
    const strength = 6;
    el.addEventListener('pointermove', (event) => {
      const rect = el.getBoundingClientRect();
      const x = ((event.clientX - rect.left) / rect.width - 0.5) * 2;
      const y = ((event.clientY - rect.top) / rect.height - 0.5) * 2;
      el.style.setProperty('--mag-x', `${(x * strength).toFixed(2)}px`);
      el.style.setProperty('--mag-y', `${(y * strength).toFixed(2)}px`);
    });
    el.addEventListener('pointerleave', () => {
      el.style.setProperty('--mag-x', '0px');
      el.style.setProperty('--mag-y', '0px');
    });
  });
};

/* --------------------------------------------------------------------------
   Floating language cards: scroll + cursor parallax, zero idle work
   -------------------------------------------------------------------------- */
const initFloatCards = () => {
  const layer = document.querySelector<HTMLElement>('[data-float-layer]');
  if (!layer || reduced() || !fineQuery.matches) return;
  const cards = [...layer.querySelectorAll<HTMLElement>('[data-float]')];
  if (!cards.length) return;
  if (cssScrollTimeline) {
    // Scroll parallax is a scroll() timeline in v3.css. Only the cursor
    // parallax is scripted, and it runs on pointermove, never on scroll.
    const inner = cards.map((slot, i) => ({ el: slot.querySelector<HTMLElement>('.float-card'), depth: Number(slot.dataset.floatDepth || 1), dir: Number(slot.style.getPropertyValue('--float-dir')) || (i % 2 === 0 ? -1 : 1) }));
    let mx = 0;
    let my = 0;
    let queued = false;
    const paintPointer = () => {
      queued = false;
      for (const card of inner) {
        if (!card.el) continue;
        const x = mx * 12 * card.depth;
        const y = my * 16 * card.depth;
        card.el.style.transform = `translate3d(${x.toFixed(2)}px, ${y.toFixed(2)}px, 0) rotate(${(card.dir * mx * 3).toFixed(2)}deg)`;
      }
    };
    window.addEventListener(
      'pointermove',
      (event) => {
        if (event.pointerType !== 'mouse') return;
        mx = (event.clientX / window.innerWidth - 0.5) * 2;
        my = (event.clientY / window.innerHeight - 0.5) * 2;
        if (queued) return;
        queued = true;
        requestAnimationFrame(paintPointer);
      },
      { passive: true },
    );
    return;
  }
  let scrollY = window.scrollY;
  let mx = 0;
  let my = 0;
  let queued = false;
  let span = 1;
  const measure = () => {
    span = Math.max(1, document.documentElement.scrollHeight - (window.innerHeight || 800));
  };
  const paint = () => {
    queued = false;
    const progress = Math.min(1, Math.max(0, scrollY / span));
    cards.forEach((card, i) => {
      const depth = Number(card.dataset.floatDepth || 1);
      const dir = i % 2 === 0 ? -1 : 1;
      const y = dir * (progress * 190 * depth) + my * 16 * depth + Math.sin(progress * Math.PI * 4 + i) * 6;
      const x = mx * 12 * depth;
      const r = dir * (mx * 3 + (progress - 0.5) * 8 * depth);
      card.style.transform = `translate3d(${x.toFixed(2)}px, ${y.toFixed(2)}px, 0) rotate(${r.toFixed(2)}deg)`;
    });
  };
  const queue = () => {
    if (queued) return;
    queued = true;
    requestAnimationFrame(paint);
  };
  window.addEventListener(
    'scroll',
    () => {
      scrollY = window.scrollY;
      queue();
    },
    { passive: true },
  );
  window.addEventListener(
    'pointermove',
    (event) => {
      if (event.pointerType !== 'mouse') return;
      mx = (event.clientX / window.innerWidth - 0.5) * 2;
      my = (event.clientY / window.innerHeight - 0.5) * 2;
      queue();
    },
    { passive: true },
  );
  window.addEventListener('resize', () => {
    measure();
    queue();
  });
  window.addEventListener('load', () => {
    measure();
    queue();
  });
  measure();
  paint();
};

/* --------------------------------------------------------------------------
   Live pipeline (anime.js)
   -------------------------------------------------------------------------- */
const initPipeline = () => {
  document.querySelectorAll<HTMLElement>('[data-pipeline]').forEach((root) => {
    const packet = root.querySelector<HTMLElement>('[data-pipeline-packet]');
    const track = root.querySelector<HTMLElement>('.site-pipeline__track');
    if (!packet || !track) return;
    if (reduced()) {
      root.dataset.active = '2';
      return;
    }

    let anim: ReturnType<typeof animate> | null = null;
    let inView = true;
    let started = false;
    const cursor = { p: 0 };

    const paint = (width: number) => {
      const progress = Math.min(1, Math.max(0, cursor.p));
      const stage = Math.min(2, Math.floor(progress * 3));
      root.dataset.active = String(stage);
      packet.style.transform = `translateX(${progress * width}px) rotate(45deg)`;
    };

    const start = () => {
      if (anim || !inView || document.hidden) return;
      if (!started) {
        started = true;
        root.classList.add('is-live');
      }
      const width = Math.max(0, track.clientWidth);
      cursor.p = 0;
      anim = animate(cursor, {
        p: 1,
        duration: 4200,
        ease: 'inOutQuad',
        loop: true,
        onUpdate: () => paint(width),
        onLoop: () => {
          cursor.p = 0;
          root.dataset.active = '0';
        },
      });
    };

    const stop = () => {
      if (!anim) return;
      anim.pause();
      anim = null;
    };

    const observer = new IntersectionObserver(
      (entries) => {
        inView = entries.some((entry) => entry.isIntersecting);
        if (inView) start();
        else stop();
      },
      { threshold: 0.01 },
    );
    observer.observe(root);

    document.addEventListener('visibilitychange', () => {
      if (document.hidden) stop();
      else start();
    });

    const onResize = () => {
      if (!anim) return;
      anim.cancel();
      anim = null;
      start();
    };
    let resizeTimer = 0;
    window.addEventListener('resize', () => {
      window.clearTimeout(resizeTimer);
      resizeTimer = window.setTimeout(onResize, 180);
    });
  });
};

/* --------------------------------------------------------------------------
   Three.js plate: imported only when the plate nears the viewport
   -------------------------------------------------------------------------- */
const initThree = () => {
  const host = document.querySelector<HTMLElement>('[data-three-scene]');
  const canvas = host?.querySelector<HTMLCanvasElement>('[data-three-canvas]');
  if (!host || !canvas || reduced()) return;
  if (!('WebGLRenderingContext' in window)) return;

  let started = false;
  const boot = async () => {
    if (started) return;
    started = true;
    let THREE: typeof import('three');
    try {
      THREE = await import('three');
    } catch {
      return;
    }

    let renderer: import('three').WebGLRenderer;
    try {
      renderer = new THREE.WebGLRenderer({
        canvas,
        alpha: true,
        antialias: false,
        powerPreference: 'low-power',
      });
    } catch {
      return;
    }

    renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, 1.5));
    renderer.setClearColor(0x000000, 0);

    const scene = new THREE.Scene();
    const camera = new THREE.PerspectiveCamera(36, 4 / 3, 0.1, 60);
    camera.position.set(0, 0, 6.6);

    const group = new THREE.Group();
    scene.add(group);

    const wireMaterial = new THREE.LineBasicMaterial({ color: 0x7089ff, transparent: true, opacity: 0.62 });
    const steelMaterial = new THREE.LineBasicMaterial({ color: 0x8c9aaa, transparent: true, opacity: 0.4 });

    const makeRing = (radius: number, tube: number, material: import('three').Material) => {
      const geometry = new THREE.TorusGeometry(radius, tube, 4, 34);
      const wire = new THREE.WireframeGeometry(geometry);
      geometry.dispose();
      return new THREE.LineSegments(wire, material);
    };

    const ringA = makeRing(1.22, 0.34, wireMaterial);
    ringA.rotation.set(Math.PI / 2.6, 0.2, 0);
    ringA.position.x = -0.52;
    const ringB = makeRing(1.22, 0.34, wireMaterial);
    ringB.rotation.set(Math.PI / 2.6, Math.PI - 0.2, 0);
    ringB.position.x = 0.52;
    group.add(ringA, ringB);

    const orbit = new THREE.LineLoop(
      new THREE.BufferGeometry().setFromPoints(
        new THREE.EllipseCurve(0, 0, 2.45, 2.45, 0, Math.PI * 2, false, 0).getPoints(64).map((p) => new THREE.Vector3(p.x, p.y, 0)),
      ),
      steelMaterial,
    );
    orbit.rotation.x = 1.22;
    group.add(orbit);

    const pointPositions: number[] = [];
    for (let i = 0; i < 84; i++) {
      const theta = (i / 84) * Math.PI * 2;
      const phi = Math.acos(1 - (2 * (i + 0.5)) / 84);
      const r = 2.9 + (i % 5) * 0.07;
      pointPositions.push(
        r * Math.sin(phi) * Math.cos(theta),
        r * Math.cos(phi) * 0.72,
        r * Math.sin(phi) * Math.sin(theta),
      );
    }
    const pointGeometry = new THREE.BufferGeometry();
    pointGeometry.setAttribute('position', new THREE.Float32BufferAttribute(pointPositions, 3));
    const points = new THREE.Points(
      pointGeometry,
      new THREE.PointsMaterial({ color: 0xe9eef0, size: 0.032, transparent: true, opacity: 0.5, sizeAttenuation: true }),
    );
    group.add(points);

    const pulseGeometry = new THREE.BufferGeometry();
    pulseGeometry.setAttribute('position', new THREE.Float32BufferAttribute([0, 0, 0], 3));
    const pulse = new THREE.Points(
      pulseGeometry,
      new THREE.PointsMaterial({ color: 0xff7f93, size: 0.085, transparent: true, opacity: 0.95, sizeAttenuation: true }),
    );
    pulse.position.set(1.34, 0.42, 0.3);
    group.add(pulse);

    const resize = () => {
      const width = host.clientWidth || 480;
      const height = host.clientHeight || 300;
      renderer.setSize(width, height, false);
      camera.aspect = width / height;
      camera.updateProjectionMatrix();
    };
    resize();

    let pointerX = 0;
    let pointerY = 0;
    host.addEventListener('pointermove', (event) => {
      const rect = host.getBoundingClientRect();
      pointerX = ((event.clientX - rect.left) / rect.width - 0.5) * 2;
      pointerY = ((event.clientY - rect.top) / rect.height - 0.5) * 2;
    });
    host.addEventListener('pointerleave', () => {
      pointerX = 0;
      pointerY = 0;
    });

    let inView = false;
    let raf = 0;
    let last = 0;
    let elapsed = 0;

    const frame = (time: number) => {
      raf = requestAnimationFrame(frame);
      if (!inView || document.hidden) return;
      const dt = last ? Math.min(0.05, (time - last) / 1000) : 0.016;
      last = time;
      elapsed += dt;
      group.rotation.y = Math.sin(elapsed * 0.22) * 0.42 + pointerX * 0.28;
      group.rotation.x = Math.sin(elapsed * 0.17) * 0.12 + pointerY * -0.14;
      points.rotation.y = elapsed * 0.05;
      pulse.position.x = Math.cos(elapsed * 0.9) * 1.34;
      pulse.position.z = Math.sin(elapsed * 0.9) * 1.34 * 0.35;
      pulse.position.y = 0.42 + Math.sin(elapsed * 1.4) * 0.18;
      renderer.render(scene, camera);
    };

    const start = () => {
      if (raf) return;
      last = 0;
      raf = requestAnimationFrame(frame);
    };
    const stop = () => {
      if (!raf) return;
      cancelAnimationFrame(raf);
      raf = 0;
    };

    const observer = new IntersectionObserver(
      (entries) => {
        inView = entries.some((entry) => entry.isIntersecting);
        if (inView) {
          host.classList.add('is-live');
          start();
        } else {
          stop();
        }
      },
      { threshold: 0.06 },
    );
    observer.observe(host);

    document.addEventListener('visibilitychange', () => {
      if (document.hidden) stop();
      else if (inView) start();
    });

    if ('ResizeObserver' in window) {
      const ro = new ResizeObserver(() => resize());
      ro.observe(host);
    } else {
      window.addEventListener('resize', resize);
    }
  };

  const waiter = new IntersectionObserver(
    (entries) => {
      if (entries.some((entry) => entry.isIntersecting)) {
        waiter.disconnect();
        void boot();
      }
    },
    { rootMargin: '240px 0px' },
  );
  waiter.observe(host);
};

/* --------------------------------------------------------------------------
   Docs shell: drawer, rail scroll memory, TOC scroll-spy
   -------------------------------------------------------------------------- */
const initDocsDrawer = () => {
  const rail = document.querySelector<HTMLElement>('[data-docs-rail]');
  const toggle = document.querySelector<HTMLButtonElement>('[data-docs-rail-toggle]');
  const backdrop = document.querySelector<HTMLElement>('[data-docs-rail-backdrop]');
  if (!rail || !toggle) return;

  const setOpen = (open: boolean) => {
    rail.classList.toggle('is-open', open);
    document.documentElement.classList.toggle('docs-drawer-open', open);
    toggle.setAttribute('aria-expanded', String(open));
    if (backdrop) backdrop.hidden = !open;
    if (open) {
      lenis?.stop();
      const first = rail.querySelector<HTMLElement>('input, a');
      first?.focus({ preventScroll: true });
    } else {
      lenis?.start();
      toggle.focus({ preventScroll: true });
    }
  };

  toggle.addEventListener('click', () => setOpen(!rail.classList.contains('is-open')));
  document.querySelectorAll('[data-docs-rail-close]').forEach((el) => {
    el.addEventListener('click', () => setOpen(false));
  });
  document.addEventListener('keydown', (event) => {
    if (event.key === 'Escape' && rail.classList.contains('is-open')) setOpen(false);
  });
};

const initRailMemory = () => {
  const rail = document.querySelector<HTMLElement>('[data-docs-rail]');
  if (!rail) return;
  const key = 'tandem:docs-rail-scroll';
  let stored = 0;
  try {
    stored = Number(sessionStorage.getItem(key) ?? '0') || 0;
  } catch {
    stored = 0;
  }
  let restored = false;
  const apply = () => {
    if (!restored) {
      restored = true;
      if (stored > 0) {
        rail.scrollTop = stored;
        requestAnimationFrame(() => {
          if (Math.abs(rail.scrollTop - stored) > 1) rail.scrollTop = stored;
        });
      } else {
        const active = rail.querySelector<HTMLElement>('[aria-current="page"]');
        if (active) {
          const top = active.offsetTop - rail.clientHeight * 0.45;
          if (top > 0) rail.scrollTop = Math.min(top, rail.scrollHeight);
        }
      }
    }
  };
  const settle = () => {
    requestAnimationFrame(() => requestAnimationFrame(() => requestAnimationFrame(apply)));
  };
  settle();
  document.fonts?.ready.then(settle);
  window.addEventListener('load', settle, { once: true });
  window.setTimeout(apply, 260);

  let queued = false;
  const save = () => {
    try {
      sessionStorage.setItem(key, String(Math.round(rail.scrollTop)));
    } catch {
      /* storage can be unavailable in private modes */
    }
  };
  rail.addEventListener(
    'scroll',
    () => {
      if (!restored || queued) return;
      queued = true;
      requestAnimationFrame(() => {
        queued = false;
        save();
      });
    },
    { passive: true },
  );
  rail.addEventListener('click', (event) => {
    if ((event.target as Element | null)?.closest('a')) save();
  });
  window.addEventListener('pagehide', save);
};

const initTocSpy = () => {
  const links = [...document.querySelectorAll<HTMLAnchorElement>('.docs-toc__link')];
  if (!links.length) return;
  const targets = links
    .map((link) => {
      const id = decodeURIComponent((link.getAttribute('href') ?? '').slice(1));
      return id ? document.getElementById(id) : null;
    })
    .filter((el): el is HTMLElement => !!el);
  if (!targets.length) return;

  const setActive = (id: string) => {
    for (const link of links) {
      const on = (link.getAttribute('href') ?? '') === `#${id}`;
      link.classList.toggle('is-active', on);
      if (on) link.setAttribute('aria-current', 'location');
      else link.removeAttribute('aria-current');
    }
  };

  if (!('IntersectionObserver' in window)) {
    setActive(targets[0].id);
    return;
  }

  const visible = new Map<Element, number>();
  const observer = new IntersectionObserver(
    (entries) => {
      for (const entry of entries) {
        if (entry.isIntersecting) visible.set(entry.target, entry.boundingClientRect.top);
        else visible.delete(entry.target);
      }
      if (!visible.size) return;
      const top = [...visible.entries()].sort((a, b) => a[1] - b[1])[0][0];
      if (top.id) setActive(top.id);
    },
    { rootMargin: `-${HEADER_OFFSET + 8}px 0px -62% 0px`, threshold: 0 },
  );
  targets.forEach((target) => observer.observe(target));
  setActive(targets[0].id);
};

/* --------------------------------------------------------------------------
   Boot
   -------------------------------------------------------------------------- */
initSmoothScroll();
initInPageAnchors();
initCursor();
initScrollProgress();
initReveals();
initHero();
initMagnetic();
initFloatCards();
initHeroInstrument();
initPipeline();
initDocsDrawer();
initRailMemory();
initTocSpy();
initThree();

reduceQuery.addEventListener?.('change', () => {
  if (reduced()) lenis?.stop();
  else lenis?.start();
});
