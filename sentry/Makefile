# The crash reporter (docs/sentry.md). Deliberately its own build: no object
# here is linked into bin/tandem, so a build without it is byte-identical to one
# with it, and SENTRY=0 never enters this directory at all. Nothing here needs a
# networking library either -- the transport is a `curl` child process -- so
# this links libc and nothing else.

CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter

VERSION := $(shell tr -d '[:space:]' < ../VERSION 2>/dev/null)

OBJS := main.o event.o send.o
DEPS := $(OBJS:.o=.d)
BIN := ../bin/tandem-sentry

all: $(BIN)

# The version a report carries, from the one place it is written down, exactly
# as the compiler and the runtime get theirs.
version.h: ../VERSION
	@printf '/* Generated from VERSION: the release a report names. */\n#define TANDEM_VERSION "%s"\n' '$(VERSION)' > $@.tmp
	@mv $@.tmp $@

main.o event.o send.o: version.h default-dsn.h

$(BIN): $(OBJS)
	@mkdir -p ../bin
	$(CC) $(CFLAGS) -o $@ $(OBJS)

%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

test: $(BIN)
	./tests/run.sh

clean:
	rm -f $(OBJS) $(DEPS) version.h $(BIN)

-include $(DEPS)

.PHONY: all test clean
