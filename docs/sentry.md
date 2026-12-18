# Crash reports (`tandem-sentry`)

Tandem tells its maintainer when the runtime dies, without telling them
anything about the machine it died on. It is **on by default**: a program that
dies of a faulting signal is reported once, and nothing else in a program's life
is.

```sh
bin/tandem run app.tdm          # reports a SIGSEGV, and nothing else
bin/tandem run app.tdm          # ... unless a person turns it off

enabled = false                  # ~/.config/tandem/sentry.conf
TANDEM_SENTRY_OFF=1 bin/tandem run app.tdm     # or one command
```

## What is reported

One thing: a program the compiler ran died of `SIGSEGV`, `SIGBUS`, `SIGILL`,
`SIGFPE`, `SIGABRT` or `SIGTRAP`. That is the runtime hitting something it could
not handle.

Everything else is invisible to it, and the list is the point:

| what happened | reported |
| --- | --- |
| a program panicked (`Range error: index 3 is out of bounds`, `Type error: …`, a failed `assert`, a stack overflow) | no — tandem has a clean message for it, so it is the program's |
| a program threw and nobody caught it | no |
| a program ended itself with `SIGTERM` or `SIGINT`, or called `os.exit` | no |
| the compiler refused the program | no |
| a warning, a lint finding, a failing test, an exit status | no |
| the runtime died of a fault | **yes** |

The rule behind the table: tandem gives every mistake a program can make a
message and an exit status, so a message is never a crash. What is left when
there is no message — a signal — is the runtime's own fault.

## Where the reporting lives

In the compiler's fault path, and in a separate program beside it. Nothing in
the runtime changes.

The compiler is the only process that outlives a program's fatal fault: it
forked the program (`compiler/build.c`), so the signal is in the wait status it
already reads. `compiler/sentry.c` is the whole of the compiler's share —
twenty lines that fork `tandem-sentry report --signal 11` and do not wait for
it. There is no pipe, no wait and no event built in the compiler, so a report
cannot delay a program, change its output, or touch its exit status.

Everything that decides anything lives in `tandem-sentry`: the kill switch, the
DSN, the install id, the rate limit and the transport. It is a small program
that links libc and nothing else — the envelope goes to `curl` as a child
process, so no TLS library is linked into tandem or into the reporter — and it
exists only while a report is on its way.

`sentry-native` is deliberately not vendored: it carries a crash handler, an
unwinder, allocator hooks and a networking stack into the address space of every
program, and by default it attaches the host name, the executable path and the
kernel to every event, which is exactly what this integration exists to avoid.

## What an event contains

| field | value |
| --- | --- |
| `exception.values[0].type` | the signal, e.g. `SIGSEGV` |
| `fingerprint` | `["tandem", "fatal-fault", <signal>]` |
| `tags.tandem.signal` | the signal |
| `tags.tandem.install` | a random 16-character install id, when there is one |
| `release` | `tandem@<version>` |
| `sdk` | `tandem-sentry <version>` |

There is no `user`, no `contexts`, no `server_name`, no `modules`, no
breadcrumbs and no `extra`, so there is nowhere for a source path, a message, a
program's output, a host name, a user name, an address, an environment variable,
an argument list or a duration to travel. `sentry/event.c` builds the JSON from
those fields alone and `sentry/tests/run.sh` fails if a path, a host name or a
user name reaches the bytes it writes.

The install id is the one thing that can join two events, and it is what tells
one machine's crash loop from two machines' crashes. It is 16 hex characters
from `/dev/urandom` — not a host name, a user, a path or a time — it lives in
`~/.config/tandem/install-id`, and `tandem-sentry --rotate-install-id` replaces
it. Sentry's per-event `event_id` is the other identifier, and it is generated
per event and stored nowhere.

## The DSN, and why it is in the source

`sentry/default-dsn.h` holds the project's DSN and is committed on purpose. A
Sentry DSN is a write-only ingest key: it can add events to one project and do
nothing else — it cannot read an event, read a setting or change the account.
Sentry's own clients embed one in every shipped app, and a DSN that is not in
the shipped binary is a DSN that reports nothing. The next reader should not
"fix" it into a secret.

The boundary is what a key can *do*. An auth token, a read-scoped API key, an
org token, or anything that can pull data or change the account never belongs in
a repository. That is a different kind of key and this is not it.

Containment for the abuse an embedded key invites is the rate limit below and
the project's own quota, not secrecy.

## Turning it off

Two settings, neither needs a rebuild:

```ini
# ~/.config/tandem/sentry.conf   ($TANDEM_SENTRY_CONFIG names another file)
enabled = false
```

```sh
TANDEM_SENTRY_OFF=1 bin/tandem run app.tdm     # any non-empty value
```

The environment variable is the cheap half: the compiler reads it before it
starts anything, so an inert build forks no process at all, and the reporter
reads it again. `enabled = false` is the durable half, and it is the switch: a
DSN in the environment says where a report would go, it does not overrule it.

`dsn` in the same file (and `TANDEM_SENTRY_DSN`) overrides the compiled-in DSN;
an empty value is a DSN of nothing, which is how a report is turned off for one
command while the rest stands:

```sh
TANDEM_SENTRY_DSN= bin/tandem run app.tdm
```

## The rate limit

One report an hour and ten a day, counted in `~/.config/tandem/sentry.state`
before each send, so a program that crashes in a loop cannot spend the project's
quota. A machine that cannot keep the count — no writable config directory, say
— sends nothing. Delivery is tried at most twice and never waited for.

## No network

A machine with no network still runs its programs and loses nothing:

- **Spool instead of send.** `TANDEM_SENTRY_SPOOL=<dir>` writes each envelope to
  a file in that directory and opens no socket, so an offline machine can keep
  its reports and forward them later.
- **A ceiling on the send.** `curl` gets 3 seconds to connect and 5 in total.
  Nothing waits for it: the compiler has already returned and the program is
  already dead.
- **One line, and only on failure.** A report that cannot be sent prints one
  `tandem-sentry:` line on stderr; a report that is sent prints nothing.
- **No `curl` at all** is the same case: one line, and the program's exit status
  is not touched.

The DSN is passed to `curl` on its standard input, never on its command line, so
the key does not appear in `ps` on a shared machine, and it appears in no message
either — a DSN that will not parse produces `the configured DSN is not a Sentry
DSN`, which names no key.

## Building with it, and without

```sh
make             # bin/tandem and bin/tandem-sentry: reporting is on by default
make SENTRY=0    # bin/tandem only: no reporter, no fault hook, no networking
make test-sentry # the reporter's tests, and the compiler hook's, with no network
```

`SENTRY=0` leaves `compiler/sentry.c` out of the build and its one call site out
of `compiler/build.c`, so a distribution with no networking stack builds and
works, and its compiler is byte-identical to one that never had this. Switching
the flag needs `make clean`, because the objects do not know their flags
changed.

The runtime is not involved either way: `runtime/` is unchanged by all of this,
so a compiled program's machine code and every benchmark row are exactly what
they were.
