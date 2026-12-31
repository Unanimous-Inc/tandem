# Tandem: build the compiler. The runtime is compiled on demand by the
# compiler itself and cached by a hash of its sources.
#
# Object files are built separately so that `make -j` compiles the seventeen
# translation units in parallel; a serial build of the same sources takes about
# three times as long.

CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter

# Link with LLD when it is installed: the same object files, a fraction of the
# link time, and deterministic output. ld64.lld is the name macOS ships, so the
# probe accepts either, and it test-links a tiny program because a linker that
# answers --version can still fail against the host's SDK. Override with
# `make LLD=` to use the system linker.
LLD := $(shell if command -v ld.lld >/dev/null 2>&1 || command -v ld64.lld >/dev/null 2>&1; then t=$$(mktemp -d) && printf 'int main(void){return 0;}\n' >$$t/p.c && $(CC) -fuse-ld=lld $$t/p.c -o $$t/p >/dev/null 2>&1 && echo -fuse-ld=lld; rm -rf $$t; fi)

# The version a release is tagged with. `VERSION` is the only place it is
# written down: the Makefile turns it into a header for the compiler and one for
# the runtime, so `tandem --version` and `os.versions.tandem` cannot disagree
# with the tag.
VERSION := $(shell tr -d '[:space:]' < VERSION 2>/dev/null)

RUNTIME_DIR := $(abspath runtime)
COMPILER_SRCS := $(wildcard compiler/*.c)
COMPILER_HDRS := $(wildcard compiler/*.h)
COMPILER_OBJS := $(COMPILER_SRCS:.c=.o)
DEPS := $(COMPILER_OBJS:.o=.d)

all: bin/tandem

# The runtime objects an own-backend program would otherwise compile on its
# first build, built here so a compiler built from source starts no C compiler
# of its own when it builds an own-backend program. The own backend does not
# compile C, so it links these; the LLVM backend compiles the runtime itself.
# The Tandem runtime modules are left out: the own backend compiles them on
# demand. Linux only: macOS keeps compiling the runtime on demand.
ifeq ($(shell uname -s),Linux)
PREBUILT_CC := $(shell command -v clang >/dev/null 2>&1 && echo clang || echo $(CC))
PREBUILT_STAMP := bin/.runtime-prebuilt
all: $(PREBUILT_STAMP)

$(PREBUILT_STAMP): bin/tandem VERSION $(wildcard runtime/*.c runtime/*.h runtime/tdm/*.tdm)
	@TANDEM_CC="$(PREBUILT_CC)" ./bin/tandem runtime-prebuilt runtime/prebuilt --no-tdm >/dev/null
	@touch $@
endif

# Generated, not committed: a checkout that has never been built has no version
# header to be stale. Both are rewritten only when VERSION changes, and the
# runtime's is part of the runtime sources' content hash, so a version bump
# recompiles the runtime instead of reusing objects that carry the old string.
compiler/version.h: VERSION
	@printf '#define TANDEM_VERSION "%s"\n' '$(VERSION)' > $@.tmp
	@mv $@.tmp $@

runtime/version.h: VERSION
	@printf '/* Generated from VERSION: the project version a release is tagged with. */\n#define TANDEM_VERSION "%s"\n' '$(VERSION)' > $@.tmp
	@mv $@.tmp $@

bin/tandem: $(COMPILER_OBJS) runtime/version.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $(LLD) -o $@ $(COMPILER_OBJS) -lm

compiler/main.o compiler/dynlib.o compiler/build.o: compiler/version.h

compiler/%.o: compiler/%.c
	$(CC) $(CFLAGS) -DTANDEM_RUNTIME_DIR=\"$(RUNTIME_DIR)\" -MMD -MP -c -o $@ $<

test: bin/tandem
	./tests/run.sh
	./tests/tooling.sh
	./tests/elf.sh
	./tests/own-elf.sh
	./tests/tiny.sh
	./tests/elf-writer.sh
	./tests/macho-writer.sh
	./tests/arm64-macho.sh
	./tests/arm64-macho-exec.sh
	./tests/link.sh
	./tests/guard-tests.sh
	./tests/gc-tests.sh
	./tests/gc-stackmap.sh
	./tests/layout-tests.sh
	./tests/negative.sh
	./tests/ir-verify.sh
	./tests/opt-promote.sh
	./tests/differential.sh
	./tests/tdm-runtime.sh
	./tests/no-toolchain.sh

# The S5 landing gate on its own: a build with no C compiler or LLVM tool
# on PATH and binaries whose DT_NEEDED names no LLVM library.
test-no-toolchain: bin/tandem
	./tests/no-toolchain.sh

# The tooling checks on their own: fmt, lint, check, repl, pkg, and the v5
# own-IR unit tests (builder, canonical printer, parser).
test-tools: bin/tandem
	./tests/tooling.sh
	./tests/ir-tests.sh
	./tests/opt-promote.sh
	./tests/ir-dce.sh
	./tests/opt-bounds-tests.sh
	./tests/opt-tests.sh
	./tests/own-elf.sh
	./tests/tiny.sh
	./tests/elf.sh
	./tests/elf-writer.sh
	./tests/macho-writer.sh
	./tests/arm64-macho.sh
	./tests/arm64-macho-exec.sh
	./tests/link.sh

# The own-IR unit tests on their own.
test-ir:
	./tests/ir-tests.sh
	./tests/ir-dce.sh
	./tests/opt-bounds-tests.sh

# Bounds-check elision end to end through the own backend.
test-opt-bounds: bin/tandem
	./tests/opt-bounds.sh

# The own-IR optimization pipeline: pass order, switching, record and trace.
test-opt:
	./tests/opt-tests.sh

# The IR verifier refusal suite (tests/ir, cases 2500-2519).
test-ir-verify: bin/tandem
	./tests/ir-verify.sh

# The documents' machine-checkable claims against this compiler: SPEC.md's
# keyword list, primitive type names and flag table, and every Tandem block in
# SPEC.md, README.md and docs/*.md. Then the website's MDX pages: their
# frontmatter contract and every Tandem sample in site/src/content/docs, with
# the guard's own self-test.
test-docs: bin/tandem
	./tests/docs.sh
	./tests/site-docs.sh
	./tests/site-docs-selftest.sh

# The website's MDX pages on their own: every tandem fence compiles, every
# tandem-refused fence is refused, and the frontmatter contract holds.
test-site-docs: bin/tandem
	./tests/site-docs.sh
	./tests/site-docs-selftest.sh

# Programs the type-checker must refuse, each paired with a twin it must accept.
test-negative: bin/tandem
	./tests/negative.sh

# The same computation through Tandem and a reference interpreter.
test-differential: bin/tandem
	./tests/differential.sh

# Runtime files ported to Tandem, compared against their C twins.
test-tdm-runtime: bin/tandem
	./tests/tdm-runtime.sh

# Bounded allocation in a loop must not grow the live set. Separate from `test`
# because each case allocates millions of objects and would dominate the run.
test-leaks: bin/tandem
	./tests/leaks.sh

# No-std mode: core builds with no runtime attached, alloc links only the heap
# and collector subset, and a call above the tier is refused naming the tier.
# The symbol guard then scans the linked binaries for forbidden symbols.
test-nostd: bin/tandem
	./tests/no-std.sh
	./tests/no-std-symbols.sh
	./tests/collections.sh

# Rebuild the three tier hello-world binaries and print their sizes.
measure-nostd: bin/tandem
	./tools/measure-nostd.sh

# The same cases with the collector running after every allocation. Stronger,
# slower, and the only mode in which a mistake in the collector itself shows up
# as a leak rather than as a wrong answer.
test-leaks-stress: bin/tandem
	TANDEM_LEAK_STRESS=1 ./tests/leaks.sh

test-fuzz: bin/tandem
	./tests/fuzz.sh

# The compiler front end under AddressSanitizer and UndefinedBehaviorSanitizer:
# random bytes and mutations of valid programs into the lexer, parser and
# checker, expecting a clean diagnostic or a controlled error.
test-front-fuzz: compiler/version.h
	./tests/front-fuzz.sh

# The standard-library text surfaces under AddressSanitizer and
# UndefinedBehaviorSanitizer: HTML escaping, URL decoding, router matching and
# session cookie parsing on adversarial bytes.
test-stdlib-fuzz: compiler/version.h runtime/version.h
	./tests/stdlib-fuzz.sh

# Dynamic libraries: a host loading compiled plugins at run time. Builds its own
# libraries with `--shared`, so it runs clang several times.
test-plugins: bin/tandem
	./tests/plugins.sh

# C-ABI modules: a .tdm built with `--c-shared` and called from a C host and a
# Tandem program through a declared interface. Also builds its own objects.
test-cabi: bin/tandem
	./tests/cabi.sh

# The SysV x86-64 calling convention: compiler/x64_abi.c emits assembly that the
# host C compiler links against probes for argument registers, stack alignment,
# struct eightbytes, callee-saved preservation and the varargs register-save area.
test-x64-abi:
	./tests/x64-abi.sh

# The own backend's C-ABI call planner: SysV classification and call placement
# for scalars and structs passed by value, checked against the system compiler.
test-x64-cabi:
	./tests/x64-cabi.sh

# The worker-pool unit tests drive the pool directly from a C main thread.
test-pool:
	./tests/pool-tests.sh

# The stack-overflow guard's unit tests: the chained-fault path and the
# alternate stack on a worker thread, neither reachable from a Tandem case.
test-guard:
	./tests/guard-tests.sh

# The collector's pointer test: an interior pointer retains its block, and a
# pointer into a freed block does not resurrect it.
test-gc:
	./tests/gc-tests.sh

# Exception lowering for the own backend: the throw site, the check after a
# call, the catch landing pad, finally dispatch and the unwind epilogue, as
# compiler/x64_eh.c lowers them into the own IR.
test-eh:
	./tests/eh-unit.sh

# Tagged value encoding and struct/tuple/array layout arithmetic for the own
# backend: the numbers the compiler computes against the runtime's struct
# offsets, and the emitted machine code for the tag/box/unbox intrinsics.
test-layout:
	./tests/layout-tests.sh

test-pool-tsan:
	TSAN=1 ./tests/pool-tests.sh

# The examples run; the demos only build. They are the largest programs in the
# tree and nothing else compiles them, which is how a formatter change that
# fused a type parameter's words reached main with both demos broken.
examples: bin/tandem
	./examples/run-all.sh
	./demos/build-all.sh

# The C-control harness: every row is the same workload in Tandem and in C, both
# -O2, interleaved, medians, and the ratio published. This is the table an
# optimization claim has to appear in; see benchmarks/control/README.md.
bench: bin/tandem
	./benchmarks/control/bench-control.sh

# The older Tandem-against-hand-written-C table at -O3, kept because its numbers
# are quoted in docs/benchmark-results.md.
bench-legacy: bin/tandem
	./benchmarks/bench.sh

# Tandem, C and Python on the same workloads (benchmarks/README-bench.md).
bench-suite: bin/tandem
	./benchmarks/bench-suite.sh

# The twenty-two rows quoted in docs/benchmark-results.md, with a per-row delta
# against a base tree (BENCH_22_BASE=dir) and the load beside every number.
bench-22: bin/tandem
	./benchmarks/bench-22.sh --head . $(if $(BENCH_22_BASE),--base $(BENCH_22_BASE))

clean:
	rm -rf bin $(COMPILER_OBJS) $(DEPS) compiler/version.h runtime/version.h

-include $(DEPS)

.PHONY: all test test-tools test-opt test-no-toolchain test-docs test-site-docs test-negative test-differential test-leaks test-leaks-stress test-fuzz test-x64-abi test-pool test-pool-tsan test-guard test-gc test-eh examples bench bench-legacy bench-suite bench-22 clean
