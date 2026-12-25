export interface BenchmarkRow {
  workload: string;
  size: string;
  tandemMs: number;
  cMs: number;
  ratio: number;
  verdict: 'pass' | 'fail';
  reps: number;
  repeat: number;
  tandemTotalMs: number;
}

export const benchmarkMeta = {
  rows: 22,
  passing: 2,
  geomean: 2.079,
  reps: 5,
  floorMs: 50,
  machine: 'beasted — Intel Core i7-7600U (2 cores / 4 threads), 15 GiB, Linux 7.3.9',
  commit: '9a51f9a9be2c12af06c644aaea1ea8c326942b471cd82fcd0c94b78bac3f8153',
  commitShort: '9a51f9a',
  measured: '25 December 2026',
} as const;

export const benchmarkRows: BenchmarkRow[] = [
  { workload: 'levenshtein-matrix', size: '8 x4000', tandemMs: 3.169, cMs: 0.435, ratio: 7.29, verdict: 'fail', reps: 5, repeat: 22, tandemTotalMs: 69.7 },
  { workload: 'levenshtein-matrix', size: '32 x300', tandemMs: 3.057, cMs: 0.406, ratio: 7.53, verdict: 'fail', reps: 5, repeat: 37, tandemTotalMs: 113.1 },
  { workload: 'levenshtein-matrix', size: '128 x20', tandemMs: 1.446, cMs: 0.403, ratio: 3.59, verdict: 'fail', reps: 5, repeat: 48, tandemTotalMs: 69.4 },
  { workload: 'levenshtein-matrix', size: '512', tandemMs: 1.141, cMs: 0.387, ratio: 2.95, verdict: 'fail', reps: 5, repeat: 46, tandemTotalMs: 52.5 },
  { workload: 'levenshtein-matrix', size: '2048', tandemMs: 21.221, cMs: 6.393, ratio: 3.32, verdict: 'fail', reps: 5, repeat: 3, tandemTotalMs: 63.7 },
  { workload: 'levenshtein-rows', size: '8 x4000', tandemMs: 1.236, cMs: 0.763, ratio: 1.62, verdict: 'fail', reps: 5, repeat: 67, tandemTotalMs: 82.8 },
  { workload: 'levenshtein-rows', size: '32 x300', tandemMs: 0.751, cMs: 0.429, ratio: 1.75, verdict: 'fail', reps: 5, repeat: 76, tandemTotalMs: 57.1 },
  { workload: 'levenshtein-rows', size: '128 x20', tandemMs: 0.766, cMs: 0.418, ratio: 1.83, verdict: 'fail', reps: 5, repeat: 73, tandemTotalMs: 55.9 },
  { workload: 'levenshtein-rows', size: '512', tandemMs: 0.871, cMs: 0.338, ratio: 2.58, verdict: 'fail', reps: 5, repeat: 59, tandemTotalMs: 51.4 },
  { workload: 'levenshtein-rows', size: '2048', tandemMs: 16.449, cMs: 5.652, ratio: 2.91, verdict: 'fail', reps: 5, repeat: 4, tandemTotalMs: 65.8 },
  { workload: 'levenshtein-batch', size: 'one run', tandemMs: 1.561, cMs: 0.702, ratio: 2.22, verdict: 'fail', reps: 5, repeat: 33, tandemTotalMs: 51.5 },
  { workload: 'nbody', size: '200000', tandemMs: 19.316, cMs: 15.79, ratio: 1.22, verdict: 'fail', reps: 5, repeat: 3, tandemTotalMs: 57.9 },
  { workload: 'nbody', size: '1000000', tandemMs: 95.888, cMs: 79.866, ratio: 1.2, verdict: 'fail', reps: 5, repeat: 1, tandemTotalMs: 95.9 },
  { workload: 'bintree', size: '14 x2', tandemMs: 2.762, cMs: 3.493, ratio: 0.79, verdict: 'pass', reps: 5, repeat: 26, tandemTotalMs: 71.8 },
  { workload: 'bintree', size: '16 x4', tandemMs: 22.053, cMs: 30.874, ratio: 0.71, verdict: 'pass', reps: 5, repeat: 3, tandemTotalMs: 66.2 },
  { workload: 'collection', size: '20000', tandemMs: 0.307, cMs: 0.21, ratio: 1.46, verdict: 'fail', reps: 5, repeat: 215, tandemTotalMs: 66.0 },
  { workload: 'collection', size: '50000', tandemMs: 0.767, cMs: 0.568, ratio: 1.35, verdict: 'fail', reps: 5, repeat: 79, tandemTotalMs: 60.6 },
  { workload: 'collection', size: '100000', tandemMs: 1.557, cMs: 1.112, ratio: 1.4, verdict: 'fail', reps: 5, repeat: 34, tandemTotalMs: 52.9 },
  { workload: 'collection', size: '200000', tandemMs: 3.171, cMs: 2.43, ratio: 1.3, verdict: 'fail', reps: 5, repeat: 20, tandemTotalMs: 63.4 },
  { workload: 'collection', size: '1000000', tandemMs: 17.959, cMs: 13.338, ratio: 1.35, verdict: 'fail', reps: 5, repeat: 3, tandemTotalMs: 53.9 },
  { workload: 'string-parts', size: 'one run', tandemMs: 0.258, cMs: 0.027, ratio: 9.56, verdict: 'fail', reps: 5, repeat: 212, tandemTotalMs: 54.7 },
  { workload: 'map-set', size: 'one run', tandemMs: 639.002, cMs: 417.607, ratio: 1.53, verdict: 'fail', reps: 5, repeat: 1, tandemTotalMs: 639.0 },
];

export const passingRows = benchmarkRows.filter((row) => row.verdict === 'pass');

export const exceptionGroups = [
  { workload: 'levenshtein-matrix', reason: 'The per-cell loop still pays the checked character read (two range tests plus the ASCII flag), the double induction counter conversions and a boxed call boundary; the instruction-table diagnostic shows the same gap on every row.' },
  { workload: 'levenshtein-rows', reason: 'The per-cell loop still pays the checked character read (two range tests plus the ASCII flag), the double induction counter conversions and a boxed call boundary. The 2048 row is parity on retired instructions (0.997x) yet takes 2.91x the C wall time, so its remaining gap is time per instruction (cache / code layout), not an instruction-count gap.' },
  { workload: 'levenshtein-batch', reason: 'The per-cell loop still pays the checked character read (two range tests plus the ASCII flag), the double induction counter conversions and a boxed call boundary.' },
  { workload: 'nbody', reason: 'The five-body kernel is ~1.2x slower on wall time (1.10x on retired instructions): the boxed numeric ABI keeps the inner body from inlining the way clang inlines the C twin.' },
  { workload: 'collection', reason: 'Three closure callbacks per element through tandem_arr_method plus one heap Str per element make the pipeline a flat ~1.3-1.5x at every size; the repeated timed region also carries the GC of its own garbage.' },
  { workload: 'string-parts', reason: "Under the 50 ms floor this row no longer passes: the C twin writes its 800 KB buffer cache-hot in 0.027 ms a repetition, against Tandem's Builder at 0.258 ms a repetition." },
  { workload: 'map-set', reason: 'The row builds a million map keys as "k" + n and looks each one up. To reach 1.00x the language would have to stop materializing a fresh string per key: a map keyed by a composite (text, number) value, or a short-string-in-value type. Both have been priced and declined twice.' },
];
