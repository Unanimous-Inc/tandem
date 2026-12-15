# The program itself (`process`)

`process` is the running program seen from the inside: its arguments, its
working directory and status, its two output streams, and the children it
starts. It is the Node-shaped view of what `os` exposes with C's names
(`getpid`, `fork`, `execv`, `waitpid`), and the two report the same process —
`process.pid` and `os.pid` are one number, and `process.argv` is `os.argv`.

Where `os` has a single blocking `spawnSync`, `process` splits starting a child
from collecting it, so a program can run one child while it does its own work.

```tandem
process.stdout.write("scanning\n");
const pid = process.spawn("sh", ["-c", "find . -name '*.tdm' | sort"]);
// ... the child runs while this program keeps going ...
const r = process.wait(pid);
if (r.code === 0) print(r.stdout);
```

## Arguments and identity

| Read | Type | Notes |
|---|---|---|
| `process.argv` | `string[]` | The binary name in slot 0, then the arguments. |
| `process.argv0` | `string` | The binary name, as the program was invoked. |
| `process.execPath` | `string` | The resolved path of the binary. |
| `process.execArgv` | `string[]` | |
| `process.pid`, `process.ppid` | `number` | |
| `process.platform`, `process.arch` | `string` | `"linux"`, `"x64"`. |
| `process.env` | `object` | A snapshot of the environment at each read; `env` is the live view. |
| `process.release`, `process.version`, `process.versions` | | The runtime's own versions. |
| `process.devNull`, `process.EOL` | `string` | `"/dev/null"`, `"\n"`. |
| `process.exitCode` | `number` | The status main returns; `os.setExitCode` writes the same field. |

The global `argv` is still the argument tail without the binary name;
`process.argv` is the C-shaped array that includes it.

| Call | Returns | Notes |
|---|---|---|
| `process.cwd()` | `string` | Also `os.cwd()`, `fs.cwd()`. |
| `process.chdir(path)` | `undefined` | A missing directory raises `ENOENT`. |
| `process.exit(code?)` | never | Runs the `os.onExit` handlers, then exits. |

## Writing output

| Call | Returns | Notes |
|---|---|---|
| `process.stdout.write(text)` | `number` | Bytes written to descriptor 1. |
| `process.stderr.write(text)` | `number` | Bytes written to descriptor 2. |

A write is a real `write(2)` after flushing anything `print` buffered, so the
two interleave in the order the program makes them. The argument must be a
string: anything else raises rather than being coerced, because a numeric write
is nearly always a mistake. `process.stdout.fd`, `.isTTY`, `.columns` and
`.rows` read the same as `os.stdout`.

## Children

### `process.spawn(cmd, args?, options?)`

Starts `cmd` with `args` and returns the child's pid as its handle. The program
keeps running: the child's stdout and stderr are captured into pipes the
runtime holds, its stdin is `/dev/null`, and nothing blocks until `wait`.

`options` carries two keys:

| Option | Meaning |
|---|---|
| `cwd` | The child's working directory. |
| `env` | The child's complete environment, as an object. It *replaces* the inherited one, so `{}` gives the child an empty environment; `undefined` values drop the variable and numbers are stringified. |

The program is looked up on the `PATH` in the environment the child was given,
which is Node's rule: `process.spawn("tool", [], { env: { PATH: "/opt/bin" } })`
finds `/opt/bin/tool` even when this process has no such directory on its own
`PATH`. An `env` that is not an object raises
`Type error: process.spawn env expects an object`.

```tandem
const pid = process.spawn("git", ["rev-parse", "HEAD"], {
  env: { PATH: "/usr/bin:/bin", GIT_TERMINAL_PROMPT: "0" },
});
```

A program that cannot be started — a missing file, no execute permission —
raises at `spawn` with Node's message for the same failure, after the failed
child has been reaped. It is not reported as a child that exited 127:

```
Error: spawn /definitely/not/here ENOENT
Error: spawn /etc/passwd EACCES
```

The errno word is the one Node uses, so a program that matches on `ENOENT`
keeps working.

### `process.wait(pid)`

Blocks until that child exits, draining both streams, and returns:

```tandem
{ code: number | null, signal: string | null, stdout: string, stderr: string }
```

`code` is the exit status, or `null` when a signal ended the child, in which
case `signal` names it (`"SIGKILL"`, `"SIGTERM"`). Both pipes are read
together, so a child that fills one stream while writing the other cannot
wedge itself.

A pid this process never started, or one that has already been waited on,
raises `Error: process.wait: no child with pid N` rather than hanging.

Children are reaped by `wait`; a program that exits without waiting leaves its
children to the kernel, and a program that starts many children should wait on
them. Nothing here detaches a child into its own process group.

### `process.exec(command)`

The convenience form: runs `command` through `/bin/sh -c`, waits for it, and
returns the same object without throwing on a non-zero status.

```tandem
const r = process.exec("grep -c TODO README.md");
if (r.code === 1) println("no matches");
```

The `os` shapes remain for the cases they cover better: `os.spawnSync` when
there is nothing to do while the child runs, `os.spawn`/`os.exec` (promises, on
the worker pool) when the wait should be an `await`, and `os.execFileSync` when
a program must run without a shell. `os.spawn`'s `env` replaces the environment
too, but it resolves a bare program against *this* process's `PATH`, where
`process.spawn` resolves it against the child's.

## Signals

| Call | Returns | Notes |
|---|---|---|
| `process.kill(pid, signal?)` | `boolean` | `true` once sent. `signal` defaults to `SIGTERM`; `0` only checks that the pid exists. |
| `process.signalName(number)` | `string` or `null` | `"SIGTERM"`; `null` for a number this system does not name. |
| `process.signalNumber(name)` | `number` or `undefined` | Accepts `"SIGTERM"`, `"sigterm"` or `"term"`. |
| `process.signals` | `object` | The name-to-number map, the same one as `os.constants.signals`. |

`process.kill` raises on a failure — `Error: kill ESRCH` for a pid that is
gone, or `Error: unknown signal 'SIGBOGUS'` for a name this system does not
define — and `process.signals` covers the signals this system defines, not a
fixed list.

## Errors

Every failure on this surface is a Tandem exception, exactly as it is in `fs`
and `os`: a program that starts an optional child, or collects a pid it no
longer has, catches it and carries on. Nothing here ends the program by
itself, and nothing here leaves a child unreaped — a failed `spawn` reaps the
child before it raises.

```tandem
try {
  const pid = process.spawn("git", ["status"]);
  const r = process.wait(pid);
  print(r.stdout);
} catch (e) {
  println("no git here: " + String(e));
}
```
