type LangId = 'python' | 'rust' | 'cpp' | 'agent';

interface Program {
  name: string;
  file: string;
  lang: string;
  code: string;
  agent?: boolean;
}

interface TourData {
  programs: Record<LangId, Program>;
  tandemCode: string;
  tandemCmd: string[];
  tandemOutput: string[];
}

const initTour = (root: HTMLElement) => {
  let data: TourData;
  try {
    data = JSON.parse(document.getElementById('tour-data')?.textContent ?? '{}') as TourData;
  } catch {
    return;
  }
  if (!data.programs) return;

  const html = document.documentElement;
  const reduceQuery = window.matchMedia('(prefers-reduced-motion: reduce)');
  const q = <T extends Element>(sel: string) => root.querySelector<T>(sel);
  const qa = <T extends Element>(sel: string) => [...root.querySelectorAll<T>(sel)];

  const codeEl = q<HTMLElement>('[data-tour-code]');
  const charsEl = q<HTMLElement>('[data-tour-chars]');
  const linesEl = q<HTMLElement>('[data-tour-lines]');
  const noteEl = q<HTMLElement>('[data-tour-note]');
  const fileEl = q<HTMLElement>('[data-tour-file]');
  const langEl = q<HTMLElement>('[data-tour-lang]');
  const title2 = q<HTMLElement>('[data-tour-title2]');
  const help2 = q<HTMLElement>('[data-tour-help]');
  const logEl = q<HTMLElement>('[data-tour-log]');
  const frozenEl = q<HTMLElement>('[data-tour-frozen]');
  const tandemEl = q<HTMLElement>('[data-tour-tandem]');
  const outputEl = q<HTMLElement>('[data-tour-output]');
  const endEl = q<HTMLElement>('[data-tour-end]');
  const countEl = q<HTMLElement>('[data-tour-count]');
  const soundBtn = q<HTMLButtonElement>('[data-tour-sound]');
  const skipBtn = q<HTMLButtonElement>('[data-tour-skip]');
  const stopBtn = q<HTMLButtonElement>('[data-tour-stop]');
  const enterBtn = q<HTMLButtonElement>('[data-tour-enter]');
  const ticks = qa<HTMLElement>('[data-tour-tick]');
  const choices = qa<HTMLButtonElement>('[data-choice]');
  const chips = qa<HTMLElement>('[data-chip]');
  const answers = qa<HTMLButtonElement>('[data-tour-answer]');
  const beats = qa<HTMLElement>('.tour-beat');

  if (!codeEl || !charsEl || !linesEl || !noteEl || !tandemEl || !outputEl) return;

  let step = 1;
  let choice: LangId | null = null;
  let typed = 0;
  let code = '';
  let raf = 0;
  let advanceTimer = 0;
  let typing = false;
  let closing = false;
  let soundOn = false;
  let audio: AudioContext | null = null;
  let previousFocus: HTMLElement | null = null;

  const beep = (freq = 620, dur = 0.02, gain = 0.018) => {
    if (!soundOn) return;
    try {
      audio ??= new AudioContext();
      if (audio.state === 'suspended') void audio.resume();
      const osc = audio.createOscillator();
      const amp = audio.createGain();
      osc.type = 'square';
      osc.frequency.value = freq;
      amp.gain.value = gain;
      osc.connect(amp).connect(audio.destination);
      osc.start();
      amp.gain.exponentialRampToValueAtTime(0.0001, audio.currentTime + dur);
      osc.stop(audio.currentTime + dur + 0.01);
    } catch {
      soundOn = false;
    }
  };

  const counts = (prefix: string) => {
    const rows = prefix.split('\n');
    const imports = rows.filter((line) => /^\s*(import\b|from\b|use\b)/.test(line) || /^\s*#include\b/.test(line)).length;
    const headers = (prefix.match(/#include/g) ?? []).length;
    const lifetimes = (prefix.match(/'a\b/g) ?? []).length;
    const semicolons = (prefix.match(/;/g) ?? []).length;
    const buildflags = choice === 'cpp' ? 1 : 0;
    return { imports, headers, lifetimes, semicolons, buildflags, lines: prefix ? rows.length : 0 };
  };

  const stopStream = () => {
    cancelAnimationFrame(raf);
    raf = 0;
    window.clearTimeout(advanceTimer);
    advanceTimer = 0;
    typing = false;
  };

  const renderTyping = () => {
    const prefix = code.slice(0, typed);
    const done = typed >= code.length;
    codeEl.textContent = prefix + (done ? '' : '▌');
    codeEl.scrollTop = codeEl.scrollHeight;
    const c = counts(prefix);
    charsEl.textContent = typed.toLocaleString('en-US');
    if (linesEl) linesEl.textContent = String(c.lines);
    for (const chip of chips) {
      const key = chip.dataset.chip as keyof typeof c;
      const value = c[key];
      chip.textContent = String(value);
      chip.parentElement?.classList.toggle('is-on', value > 0);
    }
    let note = '';
    if (choice === 'python' && c.imports > 0) note = `${c.imports} ${c.imports === 1 ? 'line is an import' : 'lines are imports'}.`;
    else if (choice === 'rust' && c.lifetimes > 0) note = `${c.lifetimes} ${c.lifetimes === 1 ? 'lifetime' : 'lifetimes'} written by hand.`;
    else if (choice === 'cpp' && c.semicolons > 4) note = `${c.semicolons} of those characters were semicolons.`;
    else if (choice === 'agent' && typed > 18) note = `${typed.toLocaleString('en-US')} characters typed. You read none of them.`;
    if (noteEl.textContent !== note) noteEl.textContent = note;
    noteEl.classList.toggle('is-loud', note.length > 0);
  };

  const finishTyping = () => {
    stopStream();
    window.clearTimeout(advanceTimer);
    advanceTimer = window.setTimeout(() => {
      if (step === 2) goAsk();
    }, 1150);
  };

  const typeNext = () => {
    if (typed >= code.length) return;
    typed += 1;
    beep(480 + (typed % 7) * 34, 0.008, 0.01);
    renderTyping();
    if (typed >= code.length) finishTyping();
  };

  const agentLogs: [number, string][] = [
    [0, 'agent: reading the task'],
    [0.12, 'agent: writing wordcount.ts'],
    [0.36, 'agent: adding types'],
    [0.6, 'agent: reaching for a runtime'],
    [0.88, 'agent: done. It runs on Node.'],
  ];

  const pushLog = (text: string) => {
    if (!logEl) return;
    const item = document.createElement('li');
    item.textContent = text;
    logEl.appendChild(item);
    logEl.scrollTop = logEl.scrollHeight;
  };

  const runAgent = () => {
    if (logEl) logEl.textContent = '';
    if (reduceQuery.matches) {
      typed = code.length;
      renderTyping();
      for (const [, text] of agentLogs) pushLog(text);
      finishTyping();
      return;
    }
    typing = true;
    let logIndex = 0;
    let last = 0;
    let acc = 0;
    const speed = 96;
    const tick = (time: number) => {
      if (!typing || step !== 2) return;
      if (!last) last = time;
      const dt = Math.min(0.05, (time - last) / 1000);
      last = time;
      acc += dt * speed;
      const add = Math.floor(acc);
      if (add > 0) {
        acc -= add;
        typed = Math.min(code.length, typed + add);
        const ratio = typed / code.length;
        while (logIndex < agentLogs.length && ratio >= agentLogs[logIndex][0]) {
          pushLog(agentLogs[logIndex][1]);
          logIndex += 1;
          beep(760, 0.012, 0.012);
        }
        renderTyping();
        if (typed >= code.length) {
          while (logIndex < agentLogs.length) {
            pushLog(agentLogs[logIndex][1]);
            logIndex += 1;
          }
          finishTyping();
          return;
        }
      }
      raf = requestAnimationFrame(tick);
    };
    raf = requestAnimationFrame(tick);
  };

  const startTyping = (lang: LangId) => {
    stopStream();
    choice = lang;
    const program = data.programs[lang];
    code = program.code;
    typed = 0;
    if (fileEl) fileEl.textContent = program.file;
    if (langEl) langEl.textContent = program.lang;
    if (title2) title2.textContent = program.agent ? 'Now watch an agent type it.' : 'Type it yourself.';
    if (help2) {
      help2.textContent = program.agent
        ? 'Your agent is typing. The counter is watching.'
        : 'Any key types the next character. Backspace deletes one.';
    }
    if (logEl) {
      logEl.textContent = '';
      logEl.hidden = !program.agent;
    }
    root.classList.toggle('is-agent', !!program.agent);
    if (stopBtn) stopBtn.textContent = program.agent ? 'Skip ahead' : "That's enough";
    renderTyping();
    if (program.agent) runAgent();
  };

  const focusBeat = (n: number) => {
    window.setTimeout(() => {
      if (n === 1) choices[0]?.focus({ preventScroll: true });
      else if (n === 2) codeEl.focus({ preventScroll: true });
      else if (n === 3) root.querySelector<HTMLButtonElement>('[data-tour-answer="yes"]')?.focus({ preventScroll: true });
      else if (n === 4) enterBtn?.focus({ preventScroll: true });
    }, 60);
  };

  const playOutput = () => {
    const lines: { text: string; kind: 'cmd' | 'out' }[] = [];
    for (const cmd of data.tandemCmd) lines.push({ text: `$ ${cmd}`, kind: 'cmd' });
    for (const out of data.tandemOutput) lines.push({ text: out, kind: 'out' });
    const renderLines = (count: number) => {
      outputEl.textContent = '';
      for (let i = 0; i < count; i++) {
        const span = document.createElement('span');
        span.className = lines[i].kind === 'cmd' ? 'tour-term__cmd' : 'tour-term__out';
        span.textContent = `${lines[i].text}\n`;
        outputEl.appendChild(span);
      }
    };
    if (reduceQuery.matches) {
      renderLines(lines.length);
      return;
    }
    let shown = 0;
    const start = performance.now();
    const tick = (now: number) => {
      if (step !== 4) return;
      const target = Math.min(lines.length, Math.floor((now - start) / 170));
      if (target !== shown) {
        shown = target;
        renderLines(shown);
        if (shown === lines.length) return;
      }
      if (shown < lines.length) raf = requestAnimationFrame(tick);
    };
    renderLines(0);
    raf = requestAnimationFrame(tick);
  };

  const goAsk = () => {
    stopStream();
    if (frozenEl) {
      const c = counts(code.slice(0, typed));
      frozenEl.textContent = `${typed.toLocaleString('en-US')} characters · ${c.lines} ${c.lines === 1 ? 'line' : 'lines'} · frozen`;
    }
    setStep(3);
  };

  const setStep = (n: number) => {
    stopStream();
    step = n;
    root.dataset.step = String(n);
    beats.forEach((beat) => beat.toggleAttribute('inert', Number(beat.dataset.beat) !== n));
    if (countEl) countEl.textContent = `${String(n).padStart(2, '0')} / 04`;
    ticks.forEach((tick, index) => tick.classList.toggle('is-on', index < n));
    beep(n === 3 ? 520 : 700, 0.05, 0.02);
    if (n === 4) {
      tandemEl.textContent = data.tandemCode;
      endEl?.classList.remove('is-run');
      void endEl?.offsetWidth;
      endEl?.classList.add('is-run');
      playOutput();
    }
    focusBeat(n);
  };

  const dissolve = () => {
    if (closing) return;
    closing = true;
    stopStream();
    try {
      localStorage.setItem('tandem-tour', 'done');
    } catch {
      /* private mode: the tour simply plays again next time */
    }
    html.classList.remove('tour-pending');
    html.classList.remove('tour-open');
    root.classList.add('is-closing');
    window.dispatchEvent(new CustomEvent('tandem:tour', { detail: { open: false } }));
    const done = () => {
      root.classList.remove('is-open', 'is-closing');
      root.hidden = true;
      const heading = document.querySelector<HTMLElement>('[data-hero-title]');
      heading?.focus({ preventScroll: true });
      if (previousFocus && document.contains(previousFocus)) previousFocus.focus({ preventScroll: true });
    };
    if (reduceQuery.matches) done();
    else window.setTimeout(done, 520);
  };

  const focusables = () =>
    qa<HTMLElement>(
      'button:not([disabled]):not([tabindex="-1"]), a[href], input, select, textarea, [tabindex]:not([tabindex="-1"])',
    ).filter((el) => {
      if (el.closest('[hidden]') || el.getClientRects().length === 0) return false;
      const style = getComputedStyle(el);
      return style.visibility !== 'hidden' && style.display !== 'none';
    });

  const onKeydown = (event: KeyboardEvent) => {
    if (closing || !root.classList.contains('is-open')) return;
    if (event.key === 'Escape') {
      event.preventDefault();
      dissolve();
      return;
    }
    if (event.key === 'Tab') {
      const list = focusables();
      if (!list.length) return;
      const first = list[0];
      const last = list[list.length - 1];
      const active = document.activeElement as HTMLElement | null;
      if (!active || !list.includes(active)) {
        event.preventDefault();
        (event.shiftKey ? last : first).focus();
      } else if (event.shiftKey && active === first) {
        event.preventDefault();
        last.focus();
      } else if (!event.shiftKey && active === last) {
        event.preventDefault();
        first.focus();
      }
      return;
    }
    if (step === 1 && (event.key === 'ArrowRight' || event.key === 'ArrowDown' || event.key === 'ArrowLeft' || event.key === 'ArrowUp')) {
      const index = choices.indexOf(document.activeElement as HTMLButtonElement);
      if (index >= 0) {
        event.preventDefault();
        const dir = event.key === 'ArrowRight' || event.key === 'ArrowDown' ? 1 : -1;
        choices[(index + dir + choices.length) % choices.length].focus();
      }
      return;
    }
    if (step === 2 && choice && !data.programs[choice].agent) {
      const active = document.activeElement as HTMLElement | null;
      const onButton = active?.tagName === 'BUTTON';
      if (event.key === 'Tab') return;
      if (event.key === 'Backspace') {
        event.preventDefault();
        if (typed > 0) {
          typing = true;
          window.clearTimeout(advanceTimer);
          typed -= 1;
          renderTyping();
        }
        return;
      }
      if (onButton && (event.key === ' ' || event.key === 'Enter')) return;
      if (event.key.length === 1 && !event.ctrlKey && !event.metaKey && !event.altKey && !event.isComposing) {
        event.preventDefault();
        typeNext();
      }
    }
  };

  choices.forEach((button) => {
    button.addEventListener('click', () => {
      const id = button.dataset.choice as LangId;
      beep(880, 0.03, 0.02);
      setStep(2);
      startTyping(id);
    });
  });

  stopBtn?.addEventListener('click', () => {
    goAsk();
  });

  answers.forEach((button) => {
    button.addEventListener('click', () => {
      setStep(4);
    });
  });

  enterBtn?.addEventListener('click', () => dissolve());
  skipBtn?.addEventListener('click', () => dissolve());

  soundBtn?.addEventListener('click', () => {
    soundOn = !soundOn;
    soundBtn.setAttribute('aria-pressed', String(soundOn));
    soundBtn.textContent = soundOn ? 'Sound on' : 'Sound off';
    if (soundOn) beep(720, 0.06, 0.03);
  });

  // Open
  root.hidden = false;
  previousFocus = document.activeElement instanceof HTMLElement ? document.activeElement : null;
  html.classList.add('tour-open');
  root.classList.add('is-open');
  setStep(1);
  window.dispatchEvent(new CustomEvent('tandem:tour', { detail: { open: true } }));
  document.addEventListener('keydown', onKeydown);
};

const tourRoot = document.querySelector<HTMLElement>('[data-onboarding]');
if (tourRoot && document.documentElement.classList.contains('tour-pending')) initTour(tourRoot);
