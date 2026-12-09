# Tandem feature map

One file per user-facing feature, with what it is, how a user reaches it, how
to drive it, and what proves it works. The map is the maintained verification
source: a proof that drives one convenient entry point is incomplete when the
map lists others.

| Feature | Surface | File |
|---|---|---|
| Compile and run | `bin/tandem run` | [compile-and-run.md](compile-and-run.md) |
| Native build | `bin/tandem build` | [native-build.md](native-build.md) |
| IR and assembly inspection | `bin/tandem ir` / `asm` | [ir-inspection.md](ir-inspection.md) |
| Diagnostics | compile errors, uncaught exceptions | [diagnostics.md](diagnostics.md) |

Not yet mapped (add when driven): module imports (`import` / `export`),
coroutines and async (`fn*`, `async fn`, `for await`), the TUI demos
(`demos/`), and the `make test` suite as a whole.
