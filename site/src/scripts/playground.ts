// The playground page: reads a program from the editor, hands it to a Web
// Worker running the Tandem interpreter, and prints stdout, stderr and the exit
// status. The worker is created with the page, so pressing Run makes no
// network request at all.

interface Example {
  id: string;
  name: string;
  source: string;
}

const RUN_TIMEOUT_MS = 8000;

export function initPlayground() {
  const root = document.querySelector<HTMLElement>('[data-playground]');
  if (!root) return;

  const sourceEl = root.querySelector<HTMLTextAreaElement>('[data-pg-source]');
  const runBtn = root.querySelector<HTMLButtonElement>('[data-pg-run]');
  const clearBtn = root.querySelector<HTMLButtonElement>('[data-pg-clear]');
  const exampleEl = root.querySelector<HTMLSelectElement>('[data-pg-example]');
  const statusEl = root.querySelector<HTMLElement>('[data-pg-status]');
  const exitEl = root.querySelector<HTMLElement>('[data-pg-exit]');
  const stdoutEl = root.querySelector<HTMLElement>('[data-pg-stdout]');
  const stderrEl = root.querySelector<HTMLElement>('[data-pg-stderr]');
  const placeholderEl = root.querySelector<HTMLElement>('[data-pg-placeholder]');
  const messageEl = root.querySelector<HTMLElement>('[data-pg-message]');
  const messageTextEl = root.querySelector<HTMLElement>('[data-pg-message-text]');

  const examplesNode = document.getElementById('pg-examples');
  let examples: Example[] = [];
  if (examplesNode?.textContent) {
    try {
      examples = JSON.parse(examplesNode.textContent);
    } catch {
      examples = [];
    }
  }

  if (!sourceEl || !runBtn || !statusEl || !exitEl || !stdoutEl || !stderrEl) return;

  let worker: Worker | null = null;
  let runId = 0;
  let activeRunId = 0;
  let timeoutHandle = 0;

  const setStatus = (text: string, state: string) => {
    statusEl.textContent = text;
    statusEl.dataset.state = state;
    root.dataset.state = state;
  };

  const clearOutput = () => {
    stdoutEl.textContent = '';
    stderrEl.textContent = '';
    exitEl.textContent = '—';
    if (exitEl.dataset) exitEl.dataset.exit = '';
    if (placeholderEl) placeholderEl.hidden = false;
    setStatus('Ready', 'idle');
  };

  const unsupported = (message: string) => {
    if (messageEl) {
      messageEl.hidden = false;
      if (messageTextEl) messageTextEl.textContent = message;
    }
    runBtn.disabled = true;
    setStatus('Unavailable', 'error');
  };

  if (typeof Worker === 'undefined') {
    unsupported('This browser does not support Web Workers, so the playground cannot run Tandem code locally.');
    return;
  }

  const stopWorker = () => {
    if (timeoutHandle) {
      window.clearTimeout(timeoutHandle);
      timeoutHandle = 0;
    }
    if (worker) {
      worker.terminate();
      worker = null;
    }
    activeRunId = 0;
  };

  const ensureWorker = () => {
    if (worker) return worker;
    const created = new Worker(new URL('../workers/playground.worker.js', import.meta.url), {
      type: 'module',
    });
    created.onmessage = (event: MessageEvent) => {
      const data = event.data;
      if (!data || data.id !== activeRunId || worker !== created) return;
      if (data.type === 'output') {
        if (data.stream === 'stderr') stderrEl.textContent += data.text;
        else stdoutEl.textContent += data.text;
        return;
      }
      if (data.type === 'result') {
        if (timeoutHandle) {
          window.clearTimeout(timeoutHandle);
          timeoutHandle = 0;
        }
        runBtn.disabled = false;
        activeRunId = 0;
        if (data.stdout) stdoutEl.textContent = data.stdout;
        if (data.stderr) stderrEl.textContent = data.stderr;
        const code = typeof data.exitCode === 'number' ? data.exitCode : 1;
        exitEl.textContent = String(code);
        if (exitEl.dataset) exitEl.dataset.exit = code === 0 ? 'ok' : 'failed';
        const elapsed = Math.max(0, Math.round(data.ms ?? 0));
        setStatus(code === 0 ? `Finished in ${elapsed} ms` : `Failed (exit ${code}) in ${elapsed} ms`, code === 0 ? 'ok' : 'error');
      }
    };
    created.onerror = (event: ErrorEvent) => {
      if (worker !== created) return;
      stopWorker();
      runBtn.disabled = false;
      exitEl.textContent = '1';
      if (exitEl.dataset) exitEl.dataset.exit = 'failed';
      stderrEl.textContent += `RuntimeError: ${event.message || 'the worker failed to start'}\n`;
      setStatus('Failed', 'error');
    };
    worker = created;
    return created;
  };

  const run = () => {
    const id = ++runId;
    activeRunId = id;

    stdoutEl.textContent = '';
    stderrEl.textContent = '';
    exitEl.textContent = '…';
    if (exitEl.dataset) exitEl.dataset.exit = '';
    if (placeholderEl) placeholderEl.hidden = true;
    runBtn.disabled = true;
    setStatus('Running…', 'running');

    let current = worker;
    if (!current) {
      stopWorker();
      activeRunId = id;
      current = ensureWorker();
    }

    timeoutHandle = window.setTimeout(() => {
      if (worker !== current) return;
      stopWorker();
      runBtn.disabled = false;
      exitEl.textContent = '124';
      if (exitEl.dataset) exitEl.dataset.exit = 'failed';
      stderrEl.textContent += `RuntimeError: the program did not finish within ${RUN_TIMEOUT_MS / 1000} seconds and was stopped.\n`;
      setStatus('Timed out', 'error');
    }, RUN_TIMEOUT_MS);

    current.postMessage({ type: 'run', id, source: sourceEl.value });
  };

  ensureWorker();
  runBtn.addEventListener('click', run);

  clearBtn?.addEventListener('click', () => {
    if (activeRunId !== 0) stopWorker();
    runBtn.disabled = false;
    clearOutput();
  });

  exampleEl?.addEventListener('change', () => {
    const found = examples.find((e) => e.id === exampleEl.value);
    if (!found) return;
    root.dataset.example = found.id;
    sourceEl.value = found.source;
    clearOutput();
    runBtn.focus();
  });

  sourceEl.addEventListener('keydown', (event) => {
    if ((event.ctrlKey || event.metaKey) && event.key === 'Enter') {
      event.preventDefault();
      run();
      return;
    }
    if (event.key === 'Tab' && !event.shiftKey) {
      event.preventDefault();
      const start = sourceEl.selectionStart;
      const end = sourceEl.selectionEnd;
      sourceEl.value = sourceEl.value.slice(0, start) + '  ' + sourceEl.value.slice(end);
      sourceEl.selectionStart = sourceEl.selectionEnd = start + 2;
    }
  });

  clearOutput();
  setStatus('Ready', 'idle');
  runBtn.disabled = false;
}
