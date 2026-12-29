# Without LLVM: Tandem's own backend

**Status: this is the v5 plan.** It lands now as a design document; none of its
code stages start before v4.14 ships (Shahzain, 29 December 2026). The v4.14
scope and its release date do not change.

## The decision

Tandem's compiler is going to be ours end to end: our own IR, our own x86-64
machine-code generator (arm64 after), and our own ELF and Mach-O writer. clang
and LLVM leave the tree and the release.

Two things stay, by Shahzain's correction of the same morning:

- **LLD stays and is bundled.** The link path may be lld while the compiler is
  built, and lld remains the fallback afterwards.
- **Our own linker is a second, parallel effort**, in `Unanimous-Inc/tandem-ld`
  (thread `jam_01MAZHJWR6NP76FBDJC5MNNW4X`). It is a real later stage of this
  plan. It is designed for what Tandem emits -- one object format, our runtime,
  no general archives -- parallel from the start, judged by the link time of a
  real Tandem program on `beasted`, and the bar is mold's and LLD's published
  numbers: the fastest, not one of the fastest. Whoever is fastest on the
  published benchmark wins the default.

The plan below is ordered so every stage can land on `main` green by itself.
Nothing here is a rewrite of the front end: the lexer, parser, type checker,
semantics, module system, tagged value encoding (`runtime/layout.h`) and the
runtime ABI are kept.

## Where the compiler is today

At `98ea33d0edd8efb7b829235fe862f462365ff642cf56c521fc7eeee5aee3b440`
(29 December 2026):

```
source -> lexer.c -> parser.c -> analyze.c/types.c -> irgen.c (LLVM IR text)
       -> clang -c (one object per partition) -> clang + ld.lld (final link)
```

- `compiler/` is 35,562 lines across `*.c` and `*.h`. The pieces this plan
  replaces are `compiler/irgen.c` (10,463 lines, which emits textual LLVM IR)
  and the toolchain half of `compiler/build.c` (1,572 lines: `TANDEM_CC`,
  `TANDEM_TOOLCHAIN`, `TANDEM_LD`, `probe_environment`, `runtime_ir`,
  `linker_name`, the `clang`/`llvm-link`/`llc` argv builders).
- `irgen.c` partitions a program into one IR module per core (up to 16,
  `backend_jobs` in `build.c`), emits LLVM IR text, and `build.c` compiles each
  partition with `clang -O3 -c`. The runtime -- 47 `.c` files and 11 `.h`
  files, 59,925 and 18,871 lines -- is compiled by clang to LLVM IR at `-O1`
  (`-S -emit-llvm`), cached by content hash under `~/.cache/tandem/runtime-*`,
  merged into partition 0 with `llvm-link`, then the objects are linked by
  `clang` driving `ld.lld`.
- Every compile also runs four clang probes at compile time
  (`probe_environment`): sqlite3, zstd, lzma headers and a test link through
  lld.
- Other paths that call clang today: `build_wasm` (`--target=wasm32-wasip1`),
  `build_library` (`--shared`), `build_c_library` (`--c-shared`),
  `build_core`/`build_alloc` (the no-std tiers), `emit_assembly` (`tandem asm`),
  and `tandem repl`, which compiles one binary per line.
- The release ships the compiler side of LLVM: `.github/workflows/release.yml`
  installs `clang-18 lld-18 llvm-18` and copies `clang`, `ld.lld`,
  `llvm-link`, `llc`, `libLLVM.so.18.1`, `libclang-cpp.so.18.1`, the clang
  resource headers and their licence texts into `toolchain/`;
  `packaging/aur/PKGBUILD` depends on `clang`; `packaging/deb/build.sh`,
  `packaging/appimage/build.sh` and `install.sh` copy and look for that
  directory.
