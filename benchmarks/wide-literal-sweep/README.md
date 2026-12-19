# wide-literal-sweep

Counts retired instructions for a 2,000-pass sweep over a 512-code-point string
held in an array, three ways: a bare control loop, the string as a compiled-in
literal, and the same content built at run time. `./run.sh` builds each with this
tree's compiler, prints the load average beside every number, and the per-character
cost is `(literal - bare) / (2000 * 512)`.

Re-derive it like this, on a box whose one-minute load is under about 8:

```
make -j2 bin/tandem
IC=~/.capy/work/ii/icount ./benchmarks/wide-literal-sweep/run.sh
```

The instrument is the retired-instruction counter (`icount`), so the numbers are
load-independent; the load is printed because a number without its tree and its
box is a memory, not a measurement.
