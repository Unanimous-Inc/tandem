# Filesystem (`fs`)

`fs` is a host object backed by POSIX calls. The default surface is
synchronous: the Node-shaped names (`readFile`, `rm`, ...) and their `*Sync`
aliases are the same function. The `*Async` variants (also reachable through
`fs.promises`) return promises and run their syscalls on the runtime's
blocking worker pool, so timers, sockets and other coroutines keep running
while the filesystem works. Work that may block in a synchronous call (a FIFO
with no writer, a network filesystem) blocks the calling coroutine, exactly
like a C `read(2)`.

Failures are Tandem exceptions with a Node-style message:

```
Error: ENOENT: No such file or directory, open '/tmp/missing'
```

They can be caught with `try`/`catch`, and inside an async function they reject
the returned promise. Successful calls return the value described below.

## Whole files

| Call | Returns | Notes |
|---|---|---|
| `fs.readFile(path)` | `string` | Raw bytes in a string; length is byte length. |
| `fs.readFileBytes(path)` | `number[]` | One number (0-255) per byte. |
| `fs.writeFile(path, data, modeOrOptions?)` | `undefined` | `data` is a string or byte array. Default mode `0666`. |
| `fs.appendFile(path, data, modeOrOptions?)` | `undefined` | Opens with `O_APPEND`. |
| `fs.exists(path)` | `boolean` | `false` for any error, including a permission error. |
| `fs.access(path, mode?)` | `boolean` | `mode` is `fs.F_OK` (default), `R_OK`, `W_OK`, `X_OK`, a bit sum, or `"r"`, `"w"`, `"x"`, `"rw"`, ... |
| `fs.stat(path)` | object | Follows symlinks. |
| `fs.lstat(path)` | object | Does not follow the final symlink. |
| `fs.truncate(path, length)` | `undefined` | |
| `fs.statfs(path)` | object | Filesystem statistics: `type`, `bsize`, `blocks`, `bfree`, `bavail`, `files`, `ffree`, `namelen`. |

`modeOrOptions` is a number (the mode), or an object with `mode` and/or
`flag` (`"w"`, `"a"`, `"wx"`, ... or a numeric `O_*` set).

## Scanning trees

A walk that reads many files and keeps one at a time should use the scanning
reader rather than `fs.readFile`:

| Call | Returns | Notes |
|---|---|---|
| `fs.scanLoad(path)` | `string` | The file's bytes. A regular file is read straight into the returned string; a file whose length is not known first (a pipe, `/proc`, an empty file) is collected in a buffer that is reused for the next scan. |
| `fs.scanRelease()` | `undefined` | Gives that buffer back. Calling it is optional, and later scans rebuild it. |

The returned string is an ordinary immutable string: it may be kept, compared
and held across later scans, and it is never invalidated by one. NUL bytes are
part of the length, exactly as with `fs.readFile`.

A walk that is looking for a byte pattern in every file it finds should hand
the whole list over instead of loading one file at a time:

| Call | Returns | Notes |
|---|---|---|
| `await fs.scanFilesAsync(paths, needle)` | `{ files, matches }` | Opens, reads and searches each file in C, several files at a time, on the worker pool's CPU class. |

`matches` holds one entry per matching line, `{ path, line, text }`, ordered by
path as the list was given and then by line -- not in the order files finished,
so the result is byte-identical to searching each file on its own. `line`
counts from 1, `text` is the line's bytes without the newline, and `files` is
how many paths were examined.

The three decisions that make a per-file loop fast are made here too, in C: a
file with no needle bytes anywhere costs one pass over its bytes and no
allocation, a file holding a NUL byte is skipped whole, and an empty file is
skipped. Lines are split on `\n`, so a file ending with a newline yields a
last, empty line that only an empty needle matches, and a CRLF file keeps its
`\r` in `text`.

A path that cannot be read rejects the promise with the error the synchronous
reader throws -- `Error: ENOENT: No such file or directory, open '/path'` --
naming the **first** such path in the list, not whichever worker failed first.
Bad arguments reject too, rather than throwing out of the call.

```tandem
const hits = await fs.scanFilesAsync(fs.glob("src/**/*.ts"), "TODO");
for (const m of hits.matches) println(m.path + ":" + m.line + ":" + m.text);
```

The scan runs on the CPU class of the worker pool, `max(1, ncpu - 1)` workers
with a bounded queue in front of them, so timers and sockets keep running while
a large tree is read. `TANDEM_WORKERS=1` makes it one file at a time, which is
the reference behaviour the parallel path has to match; see
[`worker-pool.md`](worker-pool.md).

The `stat` object has `dev`, `ino`, `mode`, `nlink`, `uid`, `gid`, `rdev`,
`size`, `blksize`, `blocks`, `atimeMs`, `mtimeMs`, `ctimeMs` (`atime`, `mtime`,
`ctime` in seconds), `type` (`"file"`, `"dir"`, `"symlink"`, `"fifo"`,
`"socket"`, `"block"`, `"char"` or `"unknown"`) and the booleans `isFile`,
`isDirectory`, `isSymbolicLink`, `isFIFO`, `isSocket`, `isBlockDevice`,
`isCharacterDevice`. Timestamps are numbers, not Date objects.

## Directories

| Call | Returns | Notes |
|---|---|---|
| `fs.mkdir(path, options?)` | `string` or `undefined` | `options` is `recursive` (boolean), a mode number, or `{ recursive, mode }`. Recursive creation makes parents and accepts an existing directory; otherwise an existing path is an error. With `recursive` the call answers the first directory it created, or `undefined` when the whole path was already there, as Node does. |
| `fs.mkdtemp(prefix)` | `string` | Appends six random characters to `prefix` and creates the directory. |
| `fs.readdir(pathOrFd, options?)` | `string[]` or object[] | `options` is `withFileTypes` (boolean) or `{ withFileTypes }`. Entries are `{ name, type, isFile, isDirectory, isSymbolicLink }`; `.` and `..` are omitted. Given a directory descriptor it reads from the descriptor's current offset. |
| `fs.opendir(path)` | `number` | Opens a directory as a descriptor (`O_DIRECTORY`); use `fs.readdir(fd)`, `fs.fstat(fd)` and `fs.close(fd)`.
| `fs.rmdir(path, options?)` | `undefined` | The directory must be empty, unless `{ recursive: true }` is given (deprecated in Node; `rm` is preferred). |
| `fs.rm(path, options?)` | `undefined` | `{ recursive, force, maxRetries, retryDelay }`. Without `recursive` a directory is an error. `force` ignores a missing path; `maxRetries`/`retryDelay` (default `0`/`100`) retry `EBUSY`, `ENOTEMPTY`, `EPERM` and `EACCES`. |

Recursive `rm` walks with `openat`/`unlinkat` and never follows a symlink: a
link inside the tree is unlinked, not descended into, and a top-level link to a
directory removes only the link.

## Names and links

| Call | Notes |
|---|---|
| `fs.rename(oldPath, newPath)` | Atomic within a filesystem. |
| `fs.unlink(path)` | Removes a file or symlink. |
| `fs.copyFile(src, dest, mode?)` | `mode` is `0`, `fs.COPYFILE_EXCL`, `fs.COPYFILE_FICLONE` or `fs.COPYFILE_FICLONE_FORCE`. Copies permission bits. Copying a file onto itself raises `EINVAL` without truncating it. |
| `fs.cp(src, dest, options?)` | `{ recursive, force }`. Directories need `recursive`. Symlinks are copied as links. |
| `fs.realpath(path)` | Canonical absolute path. |
| `fs.readlink(path)` | The link's target. |
| `fs.symlink(target, path, type?)` | `type` is ignored on POSIX. |
| `fs.link(existingPath, newPath)` | Hard link. |

## Metadata

`fs.chmod(path, mode)`, `fs.chown(path, uid, gid)`, `fs.lchown(path, uid, gid)`,
`fs.utimes(path, atime, mtime)`, `fs.lutimes(path, atime, mtime)`.
Times are seconds as numbers (fractions are allowed); `uid`/`gid` of `-1`
leave that field unchanged. Modes are masked to `07777`.

## Descriptors (the C layer)

| Call | Returns | Notes |
|---|---|---|
| `fs.open(path, flags?, mode?)` | `number` | `flags` is a Node string (`"r"`, `"r+"`, `"w"`, `"wx"`, `"a"`, `"a+"`, `"rs"`, ...) or an `O_*` bit set. Default `"r"`, mode `0666`. |
| `fs.close(fd)` | `undefined` | |
| `fs.read(fd, length?, position?)` | `string` | `length` defaults to 65536 (max 1 GiB); `position` uses `pread`, omitted uses the descriptor offset. Returns `""` at EOF. |
| `fs.readBytes(fd, length?, position?)` | `number[]` | The same read as bytes. |
| `fs.write(fd, data, position?)` | `number` | Bytes written; accepts a string or byte array. |
| `fs.fstat(fd)` | object | Same shape as `stat`. |
| `fs.fsync(fd)`, `fs.fdatasync(fd)` | `undefined` | |
| `fs.ftruncate(fd, length)` | `undefined` | |
| `fs.fchmod(fd, mode)`, `fs.fchown(fd, uid, gid)` | `undefined` | |
| `fs.futimes(fd, atime, mtime)` | `undefined` | |
| `fs.lseek(fd, offset, whence?)` | `number` | `whence` is `"set"`/`"cur"`/`"end"` or `SEEK_SET`/`SEEK_CUR`/`SEEK_END`. Returns the new offset. |
| `fs.readv(fd, buffers, position?)` | `number` | Scatter read: each element of `buffers` is a pre-sized byte array filled with up to its length. Returns the total bytes read. |
| `fs.writev(fd, buffers, position?)` | `number` | Gather write: each element is a string or byte array. Returns the total bytes written. |
| `fs.fallocate(fd, offset, length)` | `undefined` | Reserves disk space (`posix_fallocate`). |
| `fs.syncfs(fd)` | `undefined` | Flushes the filesystem holding `fd`. |

## Process state

`fs.cwd()` (alias `fs.getcwd()`) returns the working directory and
`fs.chdir(path)` changes it, so relative paths follow the process.
`fs.umask(mask?)` sets the file-creation mask and returns the previous one;
without an argument it returns the current mask unchanged. `fs.sync()` asks
the kernel to flush all filesystems.

## FIFOs and extended attributes

`fs.mkfifo(path, mode?)` creates a FIFO. Extended attributes are exposed with
`fs.getxattr(path, name)`, `fs.setxattr(path, name, value, flags?)`,
`fs.listxattr(path)` and `fs.removexattr(path, name)`, plus the descriptor
forms `fs.fgetxattr`, `fs.fsetxattr`, `fs.flistxattr` and `fs.fremovexattr`.
Values are byte strings (a string or byte array on write), names are strings,
and `listxattr` returns `string[]`. `flags` may be `XATTR_CREATE` (1) or
`XATTR_REPLACE` (2). Not every filesystem supports user attributes; an
unsupported filesystem raises `EOPNOTSUPP`.

## Searching: `glob`

`fs.glob(pattern, options?)` returns the matching paths, sorted. `pattern`
supports `*` and `?` (within one path segment), `**` (across segments) and
`[...]` character classes (`[!a-z]` negates). `options` may contain `cwd`
(the base for relative patterns, default `"."`), `dot` (include entries whose
name starts with `.`, default `false`) and `exclude` (a pattern or array of
patterns to drop, pruning matching directories). Symlinks are not followed
while walking. Brace expansion and `extglob` are not supported.

```tandem
fs.glob("src/**/*.ts");
fs.glob("**/*.md", { cwd: "/tmp/docs", exclude: "**/draft-*" });
```

## Watching

`fs.watch(path, recursive?)` creates an inotify instance and returns its
descriptor (a number). `fs.watchRead(fd)` returns the events available right
now as `{ eventType, filename, mask, cookie }` objects (`"rename"` for
create/delete/move, `"change"` otherwise) and an empty array when there are
none; `fs.watchClose(fd)` closes it. This is the low-level C-shaped layer, not
Node's `FSWatcher` object: poll it with `watchRead` and `delay`.

On macOS, where there is no inotify, `watch` keeps a snapshot of the watched
tree (the whole tree when recursive) instead; `watchRead` diffs it and returns
the same event objects — creates and deletes as `"rename"`, modified files as
`"change"`, and `cookie` 0.

```tandem
const w = fs.watch("/tmp/inbox");
for (let i = 0; i < 100; i++) {
  const events = fs.watchRead(w);
  if (events.length) { println(events[0].filename); break; }
  await delay(10);
}
fs.watchClose(w);
```

`fs.watchFile(path, callback, interval?)` is the portable half: it re-stats the
path every `interval` milliseconds (1000 by default) and calls back only when
something about the file changed -- its identity (`dev`/`ino`, so a file
replaced by a rename counts), its `size`, or its modification time. It returns
`undefined`.

The callback receives the stat object the poll just read, the same shape
`fs.stat` returns, or `undefined` when the file is not there:

```tandem
fs.watchFile("conf.tdm", (s) => {
  if (s === undefined) { println("conf.tdm is gone"); return; }
  println("conf.tdm changed, " + String(s.size) + " bytes");
}, 500);
// later, when the program is done watching:
fs.unwatchFile("conf.tdm");
```

A file that disappears is a change, and so is one that comes back after being
deleted: the callback sees `undefined` and then a stat again. A path that has
not changed calls back for nothing. `fs.unwatchFile(path)` stops the polling
(and a path nobody watches is not an error); watching the same path twice
replaces the earlier entry, as in Node, so there is one entry per path.

Two rules follow from how the poll runs. It is a timer on the coroutine
scheduler rather than a thread, so the callback is called from the scheduler's
own pass and cannot `await`; a callback that needs to wait can start a
coroutine. And a watcher is **not** a reason for the program to keep running:
with nothing else pending (no other `delay`, socket, worker job or runnable
coroutine) the program ends at its last statement, so polls happen only while
something else holds the loop open -- a server, a socket, or a `while` loop
with `await delay(...)`. A program whose whole purpose is to watch has to keep
itself alive that way.

An exception raised inside the callback has no `try` around it, so it ends the
program the way an uncaught exception does.

## Constants

`O_RDONLY`, `O_WRONLY`, `O_RDWR`, `O_CREAT`, `O_EXCL`, `O_TRUNC`, `O_APPEND`,
`O_NOFOLLOW`, `O_CLOEXEC`, `O_SYNC`, `O_DIRECTORY`, `S_IRWXU`, `S_IRUSR`,
`S_IWUSR`, `S_IXUSR`, `S_IRWXG`, `S_IRGRP`, `S_IWGRP`, `S_IXGRP`, `S_IRWXO`,
`S_IROTH`, `S_IWOTH`, `S_IXOTH`, `F_OK`, `R_OK`, `W_OK`, `X_OK`,
`COPYFILE_EXCL`.

Combine flag bits with `|`: `fs.O_RDWR | fs.O_CREAT`. `fs.constants()` returns
all of them as one object, and `S_IFMT`, `S_IFREG`, `S_IFDIR`, `S_IFLNK`,
`S_IFIFO`, `S_IFSOCK`, `S_IFBLK` and `S_IFCHR` are included for type tests.

## Asynchronous calls

These promise-returning forms run on the blocking worker pool:
`readFileAsync`, `readFileBytesAsync`, `writeFileAsync`, `appendFileAsync`,
`statAsync`, `lstatAsync`, `readdirAsync`, `mkdirAsync`, `mkdtempAsync`,
`unlinkAsync`, `renameAsync`, `realpathAsync`, `readlinkAsync`, `chmodAsync`,
`truncateAsync`, `openAsync`, `closeAsync`, `readAsync`, `readBytesAsync`,
`writeAsync`, `fstatAsync`, `fsyncAsync`, `ftruncateAsync`, `statfsAsync`,
`rmAsync`, `accessAsync` and `copyFileAsync`. `fs.promises` also carries the
nine names that had no `Async` twin: `cp`, `link`, `symlink`, `chown`, `lchown`,
`utimes`, `lutimes`, `glob` and `opendir`, each of which answers the same value
its synchronous form does with one exception noted below. `scanFilesAsync` is the
one exception to the pool: its per-file work is CPU-bound rather than blocking,
so it runs on the pool's CPU class (described under
[Scanning trees](#scanning-trees)).

```tandem
const text = await fs.readFileAsync("data.txt");
const info = await fs.statAsync("data.txt");
await fs.writeFileAsync("out.txt", text + "\n");

// Node's shape, same functions:
const { readFile, writeFile } = fs.promises;
```

Each takes the same arguments as its synchronous counterpart and resolves to
the same type. A failure rejects with the same `Error: ENOENT: ...` value that
the synchronous form throws, so `try { await ... } catch (e)` works.
Arguments are validated before the job is submitted, so a bad type also
rejects instead of throwing.

`fs.promises.opendir` answers a directory **descriptor**, not node's `Dir`
object: this runtime reads a directory through an fd, so the loop is
`opendir` then `readdir(fd)` then `close(fd)`. `cp` merges onto a directory that
already exists, stops at the first entry that fails and keeps what it copied --
the rejection names that entry -- because a copy has no rollback in the
reference either.

`fs.promises` is an object of bound asynchronous methods (read it once or use
`fs.readFileAsync` directly). It also carries `rmdir`, the promise form of the
deprecated synchronous door — the reference still ships it and only prefers
`rm`, so a missing name would be worse than a deprecated one. There is no
`fs.rmdirAsync` because the reference has no such name. `readdirAsync` takes a path, not an open
directory descriptor. Descriptor operations (`readAsync`, `writeAsync`,
`closeAsync`, ...) run on the pool: do not start two of them on the same
descriptor without awaiting the first. If the pool is full or unavailable the
call finishes inline rather than losing the operation; it still returns a
settled promise.

Callback-style overloads (`fs.readFile(path, cb)`) are not provided.

## Security notes

- Paths are checked for embedded NUL bytes before reaching the kernel.
- Every descriptor is opened with `O_CLOEXEC` where the platform has it;
  `fs.O_NOFOLLOW` is available for callers that must not follow a link.
- Recursive removal uses directory descriptors and `AT_REMOVEDIR`; it cannot
  be redirected through a symlink.
- `read` is bounded (1 GiB per call) and file reads grow with overflow checks
  against the 32-bit string length.
- Default creation modes honour the process umask. Pass an explicit mode to
  restrict further.
- `fs` is not a sandbox: a program can reach every path its process user can.
  Use the descriptor API with `O_NOFOLLOW` when operating on untrusted paths,
  and the process's own user/permissions boundary for isolation.

Not implemented: Node's `FSWatcher`/`Dir`/`FileHandle` objects, streams
(`createReadStream`/`createWriteStream`), callback-style overloads, brace
expansion in `glob`, and `openAsBlob`. `fs.watchFile` is the polling watcher
above; Node's `{ persistent, interval }` options object is not taken -- the
interval is the third argument.

## The path namespace

`path.basename(p)`, `path.dirname(p)`, `path.extname(p)` and
`path.normalize(p)` answer the string parts of a path, `path.isAbsolute(p)` is a
boolean, and `path.sep` / `path.delimiter` are the two constants (`"/"` and
`":"` here). `path.join(...)` and `path.resolve(...)` are above.

## The POSIX-shaped calls

| Call | Returns | Notes |
|---|---|---|
| `fs.lseekSync(fd, offset, whence?)` | `number` | New offset; `whence` is `0`/`1`/`2` (`"set"`, `"cur"`, `"end"` accepted). |
| `fs.readvSync(fd, buffers)` | `number` | Bytes read, scattered into the given byte arrays. |
| `fs.writevSync(fd, buffers)` | `number` | Bytes written from the given byte arrays. |
| `fs.statfsSync(path)` | object | `{ type, bsize, blocks, bfree, bavail, files, ffree, ... }`. |
| `fs.globSync(pattern, options?)` | `string[]` | Matches without brace expansion; see the glob section above. |
