import { Interpreter } from './runtime.js';

export function runTandem(source, options = {}) {
  const interp = new Interpreter(options);
  if (typeof options.onOutput === 'function') interp.onOutput = options.onOutput;
  return interp.run(source);
}
