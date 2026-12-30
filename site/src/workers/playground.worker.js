// Runs Tandem programs off the main thread. Everything happens inside the
// visitor's browser: the interpreter reads the source string, executes it and
// only posts output back. No network request is made to execute code.

import { runTandem } from '../lib/tandem/run.js';

self.onmessage = (event) => {
  const message = event.data;
  if (!message || message.type !== 'run') return;
  const id = message.id;
  const started = performance.now();
  try {
    const result = runTandem(String(message.source ?? ''), {
      maxSteps: 12_000_000,
      onOutput(text, stream) {
        self.postMessage({ type: 'output', id, text, stream });
      },
    });
    self.postMessage({
      type: 'result',
      id,
      stdout: result.stdout,
      stderr: result.stderr,
      exitCode: result.exitCode,
      ms: Math.round(performance.now() - started),
    });
  } catch (err) {
    self.postMessage({
      type: 'result',
      id,
      stdout: '',
      stderr: `RuntimeError: ${err && err.message ? err.message : String(err)}\n`,
      exitCode: 1,
      ms: Math.round(performance.now() - started),
    });
  }
};
