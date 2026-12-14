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

RUNTIME_DIR := $(abspath runtime)
COMPILER_SRCS := $(wildcard compiler/*.c)
COMPILER_HDRS := $(wildcard compiler/*.h)
COMPILER_OBJS := $(COMPILER_SRCS:.c=.o)
DEPS := $(COMPILER_OBJS:.o=.d)

all: bin/tandem

bin/tandem: $(COMPILER_OBJS)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(LLD) -o $@ $(COMPILER_OBJS) -lm

compiler/%.o: compiler/%.c
	$(CC) $(CFLAGS) -DTANDEM_RUNTIME_DIR=\"$(RUNTIME_DIR)\" -MMD -MP -c -o $@ $<

test: bin/tandem
	./tests/run.sh
	./tests/tooling.sh

# The tooling checks on their own: fmt, lint, check, repl, pkg.
test-tools: bin/tandem
	./tests/tooling.sh

# The worker-pool unit tests drive the pool directly from a C main thread.
test-pool:
	./tests/pool-tests.sh

test-pool-tsan:
	TSAN=1 ./tests/pool-tests.sh

examples: bin/tandem
	./examples/run-all.sh

bench: bin/tandem
	./benchmarks/bench.sh

clean:
	rm -rf bin $(COMPILER_OBJS) $(DEPS)

-include $(DEPS)

.PHONY: all test test-tools test-pool test-pool-tsan examples bench clean
