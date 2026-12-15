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
# probe accepts either. Override with `make LLD=` to use the system linker.
LLD := $(shell if command -v ld.lld >/dev/null 2>&1 || command -v ld64.lld >/dev/null 2>&1; then echo -fuse-ld=lld; fi)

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
	./tests/guard-tests.sh
	./tests/gc-tests.sh

# The tooling checks on their own: fmt, lint, check, repl, pkg.
test-tools: bin/tandem
	./tests/tooling.sh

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
	rm -rf bin $(COMPILER_OBJS) $(DEPS)

-include $(DEPS)

.PHONY: all test test-tools test-pool test-pool-tsan test-guard test-gc examples bench clean
