# Process and system (`os`)

`os` is the process and operating-system host object. It covers two
lineages in one namespace:

- the **C/POSIX process surface** (`getpid`, `fork`, `execv`, `waitpid`,
  `kill`, `setrlimit`, `pipe`, ...), which keeps C's names and shapes;
- the **Node shapes** from `process`, `os` and `child_process`
  (`execSync`, `spawn`, `platform`, `cpus`, `userInfo`, ...).

Where the two collide, the property follows Node's `process` object
(`os.platform`, `os.release`, `os.version`) and the kernel reading keeps a
distinct method name (`os.type()`, `os.kernelRelease()`,
`os.kernelVersion()`). Node's `os.homedir()` and `os.tmpdir()` are methods;
`os.devNull` and `os.EOL` are properties.

Failures are Tandem exceptions with a Node-style message:

```
Error: ENOENT: No such file or directory, /definitely/not/a/program
```

They can be caught with `try`/`catch`, and inside an async function they
reject the returned promise.

## Process identity and credentials

| Call | Returns | Notes |
|---|---|---|
| `os.getpid()`, `os.getppid()` | `number` | Also `os.pid`, `os.ppid`. |
| `os.getpgrp()`, `os.getpgid(pid)`, `os.setpgid(pid, pgid)` | `number` / `undefined` | |
| `os.getsid(pid)`, `os.setsid()` | `number` | |
| `os.getuid()`, `os.geteuid()`, `os.getgid()`, `os.getegid()` | `number` | |
| `os.getgroups()` | `number[]` | |
| `os.setuid(uid)`, `os.seteuid(uid)`, `os.setgid(gid)`, `os.setegid(gid)` | `undefined` | Raise `EPERM` without privilege. |
| `os.setgroups(gids)` | `undefined` | |
| `os.getlogin()` | `string` or `undefined` | |

## Environment

| Call | Returns | Notes |
|---|---|---|
| `os.getenv(name)` | `string` or `undefined` | |
| `os.setenv(name, value, overwrite?)` | `boolean` | `overwrite` defaults to `true`. |
| `os.unsetenv(name)` | `undefined` | |
| `os.clearenv()` | `undefined` | |
| `os.environ()` | object | All variables as a fresh map. |
| `os.env` | object | Snapshot of the environment at each read. |
| `os.loadEnvFile(path?)` | `undefined` | Reads `KEY=value` lines (comments, `export`, single/double quotes); defaults to `.env`. |

## Project `.env` files

A program loads its project's `.env` at start-up, before its first statement,
and `env.get(name)`, `env.has(name)`, `env.all()` and `env.NAME` read those
values. Two files are considered, in this order: `.env` in the working
directory, then `.env` in the project root — the nearest ancestor directory
holding a `package.tdm`, or failing that one holding a `.git` entry. The
working-directory file wins when both define a name, and the first definition
of a name inside a file wins. `.env.example` is never loaded, and neither is
any other `.env.*` file.

A real environment variable with the same name always wins over the file. The
values are kept apart from the process environment: they are never `setenv`'d,
so child processes do not inherit them, and they are never logged, printed, or
placed in an error message. A missing or unreadable file loads nothing and is
not an error. A malformed line — no `=`, a name that is not
`[A-Za-z_][A-Za-z0-9_]*`, or an unterminated quote — is skipped silently and
the rest of the file still loads. Lines may be blank or start with `#`, a line
may carry a leading `export`, and a value may be unquoted (an inline `#`
comment needs whitespace before it), single-quoted, or double-quoted with
`\n`, `\r`, `\t`, `\"` and `\\` escapes.

`.env` and `.env.*` are listed in the repository's `.gitignore`, so a file
holding local values cannot be committed by accident.

## Working directory, limits, priority

| Call | Returns | Notes |
|---|---|---|
| `os.cwd()`, `os.getcwd()` | `string` | Also `fs.cwd()`. |
| `os.chdir(path)` | `undefined` | |
| `os.umask(mask?)` | `number` | Previous mask; no argument reads without changing. |
| `os.nice(increment)` | `number` | New nice value. |
| `os.getpriority(which, who)`, `os.getPriority(...)` | `number` | |
| `os.setpriority(which, who, prio)`, `os.setPriority(...)` | `undefined` | |
| `os.getrlimit(resource)` | object | `{ soft, hard, resource }`; infinity is `Infinity`. |
| `os.setrlimit(resource, soft?, hard?)` | `undefined` | |
| `os.sysconf(nameOrNumber)` | `number` | `nameOrNumber` is e.g. `"SC_PAGESIZE"`, `"SC_NPROCESSORS_ONLN"` or the numeric `_SC_*` id. |

`os.constants.rlimit` has the `RLIMIT_*` names, `os.constants.priority` the
`PRIO_*` names.

## System information

`os.uname()` returns `{ sysname, nodename, release, version, machine,
domainname }`. `os.hostname()` and `os.sethostname(name)` read and write the
node name.

| Call | Returns | Notes |
|---|---|---|
| `os.type()` | `string` | `uname.sysname`, e.g. `"Linux"`. |
| `os.machine()` | `string` | `uname.machine`. |
| `os.kernelRelease()`, `os.kernelVersion()` | `string` | |
| `os.uptime()` | `number` | Seconds since boot. |
| `os.loadavg()` | `number[]` | `[1, 5, 15]` minutes. |
| `os.totalmem()`, `os.freemem()` | `number` | Bytes. |
| `os.constrainedMemory()`, `os.availableMemory()` | `number` | Bytes; the total and free figures. |
| `os.cpus()` | object[] | `{ model, speed, times: { user, nice, sys, idle, irq } }` from `/proc`. |
| `os.availableParallelism()` | `number` | Online logical CPUs. |
| `os.cpuUsage(prev?)` | object | `{ user, system }` seconds; pass the previous result to get a delta. |
| `os.memoryUsage()` | object | `{ rss, heapTotal, heapUsed, external, arrayBuffers }`. |
| `os.resourceUsage(who?)` | object | `getrusage` fields in Node's names. |
| `os.times()` | object | `{ user, nice, sys, idle, irq, childrenUser, childrenSystem, elapsed }`. |
| `os.userInfo()` | object | `{ uid, gid, username, homedir, shell }`. |
| `os.getpwnam(name)`, `os.getpwuid(uid)` | object or `undefined` | `{ uid, gid, username, homedir, shell, gecos }`. |
| `os.getgrnam(name)`, `os.getgrgid(gid)` | object or `undefined` | `{ name, gid, members }`. |
| `os.networkInterfaces()` | object | Interface name to `{ address, netmask, family, mac, internal, cidr }[]`. |
| `os.hrtime()` | `number[]` | `[seconds, nanoseconds]` from a monotonic clock. |
| `os.hrtimeBigint()` | `string` | Nanoseconds as a decimal string (no bigint type). |
| `os.endianness()` | `string` | `"LE"` or `"BE"`. |
| `os.homedir()`, `os.tmpdir()` | `string` | |

`os.argv`, `os.argv0`, `os.execPath`, `os.execArgv`, `os.platform`,
`os.arch`, `os.release`, `os.version`, `os.versions`, `os.title`, `os.pid`,
`os.ppid` mirror Node's `process` properties. `os.stdin`, `os.stdout` and
`os.stderr` are `{ fd, isTTY, columns?, rows? }` (they are not streams; use
`fs.read`/`fs.write` on the descriptor, or `print`).

## Signals

Dispositions use C's shapes:

```tandem
os.signal(os.SIGUSR2, "ignore");   // or "default", 0 (SIG_DFL), 1 (SIG_IGN)
const previous = os.signal(os.SIGUSR2, "default"); // 1
```

A **function** installs an event-loop handler instead:

```tandem
os.onSignal(os.SIGINT, (sig: f64): void => { println("caught " + sig); });
os.offSignal(os.SIGINT);
```

The C handler only writes the signal number into a self-pipe; the scheduler
polls it with its other waiters and runs the Tandem handler as a coroutine on
the event-loop thread. Handlers are cooperative: they run at the next poll
turn, not in the middle of arbitrary code, and may `await`. There is no
latency guarantee to pin down — how long that turn takes depends on the
machine — so a program that needs a deadline records one itself. Installing a
handler replaces the default action (so `SIGINT` no longer ends the program
unless the handler does). A registered handler does not keep the program
alive by itself.

**The mask is inherited, and a blocked signal is not delivered.** A signal mask
belongs to the process (per thread), inherited from whatever launched the
program, and `os.onSignal` does not change it: a supervisor that blocks the USR
signals produces a program that cannot receive them however many handlers it
installs. `os.raise` and `os.kill` on a blocked signal leave it *pending* rather
than running the handler — `os.pendingSignals()` is how to see that, and
`os.sigprocmask("unblock", [sig])` is how to lift it. A test that raises a
signal and waits for a handler is therefore testing the launcher's mask as much
as the runtime, and has to start from a mask it chose.

`SIGSEGV` and `SIGBUS` are the exception to "installing a handler replaces the
default action". The runtime handles both itself to report a stack overflow, and
that action stays installed for the whole life of the program; `os.onSignal` on
either one *chains* your handler behind it rather than replacing it:

- a recursion that runs off the stack still reports
  `Stack overflow: file:line:col` and exits 1, whether or not you installed a
  handler — the report is the contract, and an overflow never continues;
- a signal a process sends (`os.raise(SIGSEGV)`, `os.kill(os.pid, SIGSEGV)`) is
  not a fault, so it reaches your handler and the program carries on;
- a genuine fault the runtime cannot explain still ends the process, because a
  fault is not something a handler can make recoverable.

`os.offSignal(SIGSEGV)` (or `os.signal(SIGSEGV, "default")`, same for `SIGBUS`)
detaches your handler, and the program is then in the state it started in: a
process-sent `SIGSEGV` no longer reaches a callback, and the guard reports an
overflow on its own. `os.signal(SIGSEGV, "ignore")` is refused with an error,
since ignoring the signal would silently retire the overflow report.

Signal arguments are numbers or names (`"SIGTERM"`, case-insensitive).
`os.kill(pid, sig)` sends (`sig` 0 only checks existence), `os.raise(sig)`
sends to the current process, `os.pendingSignals()` lists blocked pending
signals, `os.sigprocmask(how, set)` masks them (`how` is `"block"`,
`"unblock"`, `"set"` or `SIG_BLOCK`/`SIG_UNBLOCK`/`SIG_SETMASK`; `set` is a
number or `number[]`, the result is the previous mask), `os.alarm(seconds)`
arms the alarm timer, and `os.pause()` blocks until a signal (it blocks the
whole runtime, like C).

`os.exit(code?)` runs the registered exit handlers and exits. `os.abort()`
raises `SIGABRT`. `os.onExit(fn)` registers a synchronous handler (Node's
`process.on('exit')`), run once in reverse order. `os.setExitCode(n)` (or
`os.exitCode = n`) sets the status main returns.

## Commands

Synchronous forms block the calling coroutine, exactly like C:

| Call | Returns | Notes |
|---|---|---|
| `os.system(command)` | `number` | C `system()`: the raw wait status. |
| `os.popen(command, mode?)` | `number` | A `FILE*` descriptor (`"r"` default, or `"w"`). |
| `os.pclose(fd)` | `number` | Raw wait status. |
| `os.execSync(command, options?)` | `string` | Shell command; stdout. Throws on a non-zero exit. |
| `os.execFileSync(file, args?, options?)` | `string` | No shell; stdout. |
| `os.spawnSync(file, args?, options?)` | object | Never throws for a failed command. |
| `os.spawnAttached(file, args?, options?)` | object | Child inherits stdio (interactive); same result object. |

Promise-returning forms run the whole child on the blocking worker pool, so
timers, sockets and other coroutines keep running:

| Call | Resolves to | Notes |
|---|---|---|
| `os.exec(command, options?)` | object | Shell command. Rejects on a non-zero exit. |
| `os.execFile(file, args?, options?)` | object | No shell. Rejects on a non-zero exit. |
| `os.spawn(file, args?, options?)` | object | Resolves with the result even on a non-zero exit. |

The result object is Node's `spawnSync` shape:

```
{ pid, status, signal, stdout, stderr, output: [stdout, stderr],
  timedOut, truncated }
```

`status` is the exit code or `null` when killed by a signal; `signal` is the
signal name or `null`. `spawnSync` adds `error` when the program could not be
started.

Options (an object; every key is optional):

| Option | Meaning |
|---|---|
| `cwd` | Working directory for the child. |
| `env` | Complete environment (it *replaces* the inherited one; `undefined` values are dropped). |
| `input` | A string or byte array written to the child's stdin, which is then closed. |
| `shell` | Run through `/bin/sh -c` (`exec*` always do; `spawn*` only with this). |
| `timeout` | Milliseconds before the child group is killed (`SIGTERM`, then `SIGKILL`). |
| `maxBuffer` | Cap on captured bytes per stream (default 1 MiB; `0` is unlimited). |
| `truncate` | Keep the capped output instead of treating it as an error. |
| `inherit` / `stdio: "inherit"` | Let the child use the terminal's stdio (no capture). |
| `detached` | `setsid()` the child. |
| `uid`, `gid` | Set the child's credentials (needs privilege). |

## fork, exec, wait, pipes (the C layer)

| Call | Returns | Notes |
|---|---|---|
| `os.fork()` | `number` | `0` in the child, the pid in the parent. The child resets the worker pool; in-flight promises from the parent do not survive. Use `exec` soon after or keep the child simple. |
| `os.execv(path, args)` | never (on success) | Replaces the process; `args` is the argv array (argv[0] included). |
| `os.execve(path, args, env)` | never | `env` is an object. |
| `os.execvp(file, args)`, `os.execvpe(file, args, env)` | never | Search `PATH`. |
| `os.execl(path, arg0, ...)`, `os.execlp(...)` | never | Variadic form, at most five arguments after the path. |
| `os.wait()` | object | `{ pid, status, signal, rawStatus, ... }`. |
| `os.waitpid(pid, options?)` | object | Adds `changed` (`false` for a `WNOHANG` miss). |
| `os.pipe()` | `number[]` | `[readFd, writeFd]`. |
| `os.dup(fd)`, `os.dup2(oldFd, newFd)`, `os.close(fd)` | `number` / `undefined` | |
| `os.decodeStatus(status)` | object | Decodes a raw wait status. |

`waitpid`-style status objects carry `status` (exit code or `null`),
`signal` (name or `null`), `signalNumber`, `stopped`, `continued` and the raw
number. Use `fs.read(fd)`, `fs.write(fd, data)` and `fs.close(fd)` on pipe
descriptors.

## Constants and properties

`os.constants` is an object with `signals`, `errno`, `priority`, `rlimit` and
`wait` maps. The same numbers are available as direct properties:
`os.SIGINT`, `os.SIGTERM`, `os.WNOHANG`, `os.PRIO_PROCESS`,
`os.RUSAGE_SELF`, ...

`os.platform` is a lowercase uname (`"linux"`); `os.arch` is Node's name
(`"x64"`, `"arm64"`, `"ia32"`, ...). `os.exitCode` and `os.title` can be
assigned; the other properties are read-only.

## Terminal, warnings and the next tick

| Call | Returns | Notes |
|---|---|---|
| `os.isatty(fd)` | `boolean` | Whether the descriptor is a terminal. |
| `os.ttyname(fd)` | `string` or `undefined` | The terminal's own name; `undefined` when the descriptor is not one. |
| `os.setTitle(text)` | `undefined` | The method form of assigning `os.title`. |
| `os.emitWarning(message, type?)` | `undefined` | Writes one warning line to stderr, the way Node does. |
| `os.nextTick(fn)` | `undefined` | Runs `fn` before the loop's next turn: sooner than `setTimeout(fn, 0)`, and it keeps the loop alive until it has run. |
