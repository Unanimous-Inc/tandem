# Tandem: build the compiler. The runtime is compiled on demand by the
# compiler itself and cached by a hash of its sources.
#
# Object files are built separately so that `make -j` compiles the ten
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

# The crash reporter (docs/sentry.md). `SENTRY=1` builds it beside the compiler
# and compiles its one call site, so reporting is available; nothing is sent
# until an owner's config file holds `enabled = true` and a `dsn`, and a machine
# that never opted in starts no process at all. `SENTRY=0` removes it -- its
# program is not built and its call site is not compiled -- so a distribution
# with no networking stack still builds and works. Switching the flag needs
# `make clean`: the objects do not know their flags changed.
SENTRY ?= 1
ifeq ($(SENTRY),0)
COMPILER_SRCS := $(filter-out compiler/sentry.c,$(COMPILER_SRCS))
else
SENTRY_CFLAGS := -DTANDEM_SENTRY
endif
COMPILER_OBJS := $(COMPILER_SRCS:.c=.o)
DEPS := $(COMPILER_OBJS:.o=.d)

all: bin/tandem

# The reporter is a program beside the compiler, not a part of it: `SENTRY=1`
# builds both, and the compiler's own sources are the same either way except for
# the one call site the flag guards.
ifeq ($(SENTRY),1)
all: bin/tandem-sentry

bin/tandem-sentry: bin/tandem
	$(MAKE) -C sentry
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

compiler/main.o: compiler/version.h

compiler/%.o: compiler/%.c
	$(CC) $(CFLAGS) $(SENTRY_CFLAGS) -DTANDEM_RUNTIME_DIR=\"$(RUNTIME_DIR)\" -MMD -MP -c -o $@ $<

test: bin/tandem
	./tests/run.sh
	./tests/tooling.sh
	./tests/guard-tests.sh
	./tests/gc-tests.sh
	./tests/negative.sh
	./tests/differential.sh

# The tooling checks on their own: fmt, lint, check, repl, pkg.
test-tools: bin/tandem
	./tests/tooling.sh

# Programs the type-checker must refuse, each paired with a twin it must accept.
test-negative: bin/tandem
	./tests/negative.sh

# The same computation through Tandem and a reference interpreter.
test-differential: bin/tandem
	./tests/differential.sh

# Bounded allocation in a loop must not grow the live set. Separate from `test`
# because each case allocates millions of objects and would dominate the run.
test-leaks: bin/tandem
	./tests/leaks.sh

# The same cases with the collector running after every allocation. Stronger,
# slower, and the only mode in which a mistake in the collector itself shows up
# as a leak rather than as a wrong answer.
test-leaks-stress: bin/tandem
	TANDEM_LEAK_STRESS=1 ./tests/leaks.sh

# The reporter's own tests: the off path, the kinds, and the bytes of an event.
# Nothing under tests/ is involved, and the suite does not need a network.
test-sentry:
	$(MAKE) -C sentry
	./sentry/tests/run.sh

ifeq ($(SENTRY),1)
test: test-sentry
endif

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

test-pool-tsan:
	TSAN=1 ./tests/pool-tests.sh

# The examples run; the demos only build. They are the largest programs in the
# tree and nothing else compiles them, which is how a formatter change that
# fused a type parameter's words reached main with both demos broken.
examples: bin/tandem
	./examples/run-all.sh
	./demos/build-all.sh

bench: bin/tandem
	./benchmarks/bench.sh

clean:
	rm -rf bin $(COMPILER_OBJS) $(DEPS) compiler/version.h runtime/version.h
	rm -f sentry/*.o sentry/*.d sentry/version.h

-include $(DEPS)

.PHONY: all test test-tools test-sentry test-negative test-differential test-leaks test-leaks-stress test-pool test-pool-tsan test-guard test-gc examples bench clean
