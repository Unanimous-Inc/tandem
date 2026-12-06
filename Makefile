# Tandem: build the compiler. The runtime is compiled on demand by the
# compiler itself and cached by a hash of its sources.

CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter
RUNTIME_DIR := $(abspath runtime)
COMPILER_SRCS := $(wildcard compiler/*.c)
COMPILER_HDRS := $(wildcard compiler/*.h)

all: bin/tandem

bin/tandem: $(COMPILER_SRCS) $(COMPILER_HDRS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DTANDEM_RUNTIME_DIR=\"$(RUNTIME_DIR)\" -o $@ $(COMPILER_SRCS) -lm

test: bin/tandem
	./tests/run.sh

examples: bin/tandem
	./examples/run-all.sh

bench: bin/tandem
	./benchmarks/bench.sh

clean:
	rm -rf bin

.PHONY: all test examples bench clean
