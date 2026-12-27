# Modules and installed packages

A specifier in `import ... from "..."` is one of two things, and which one is
decided by its shape.

| specifier | what it names | resolved |
| --- | --- | --- |
| `"redis"`, `"redis.tdm"` | an installed package | its entry module, under the loki prefix |
| `"./lib/x.tdm"`, `"../x"` | a file | relative to the importing file |
| `"/abs/x.tdm"` | a file | as written |
| `"redis/src/main.tdm"` | a file | relative to the importing file |

A **bare** specifier — no `/` in it, and not starting with `.` — is a package
name. It never falls back to a file next to the importer: a name that is not an
installed package is an error that says which command installs it.

```
import { connect } from "redis";
import { greet } from "greeter.tdm";   // the same package
```

Everything with a slash keeps working as it always did, so code that really
means a file still names the file.

A package's `package.tdm` may name its dependencies the same way: a bare entry
in `deps` is an installed package, resolved exactly as a bare import is, so
`deps = ["redis"]` and `import { connect } from "redis"` name the same package.
A path entry (`"./vendor/units"`, `"../shared"`) stays a path relative to the
package. A project package installed under `vendor/<name>/` needs no path in
`deps`: `deps = ["redis"]` finds `vendor/redis`, and a package checked out beside
the consumer resolves the same way a bare import does.

## Where packages live

`loki` installs a package as a directory under the prefix, and the compiler
reads the same prefix `loki` writes: **`$LOKI_PREFIX`**, or `$HOME/.loki` when
it is unset. That variable is read while compiling, not while running. A package
checked out beside the consumer resolves too: from the importing file's
directory upward, `<dir>/vendor/<name>/` and then `<dir>/<name>/`, if either
holds a `package.tdm`.

```
$LOKI_PREFIX/lib/redis/
  package.tdm           name = "redis"
                        entry = "src/lib.tdm"
  src/lib.tdm
  ...
```

The bare name resolves to the module that the package's own `package.tdm`
declares with **`entry`**. The importing file never needs to know the package's
internal layout, and the compiler never guesses it:

- no `entry` key → refused, and the message names the key and the file:

  ```
  tests/foo.tdm:1:1: Package 'redis' does not declare `entry` in
  /home/me/.loki/lib/redis/package.tdm; add `entry = "<its entry module>"` so
  `import ... from "redis"` can resolve
  ```

- `entry` naming a file that is not there → refused, naming the path it tried.

## A package that is not installed

The message is the one a newcomer meets first, so it names the fix:

```
tests/foo.tdm:1:1: Package 'redis' is not installed; searched
/home/me/.loki/lib/redis, /home/me/proj/vendor/redis, /home/me/proj/redis,
/home/me/vendor/redis, /home/me/redis, /vendor/redis, /redis; run `loki add
redis` to install it
```

`import("redis")` with a literal specifier follows the same rule, except that an
absent package is not an error at compile time — the optional import leaves it
to the run time, as it does for a missing file.

## What the compiler does not do

- No index and no lockfile of its own: the loader looks at
  `<prefix>/lib/<name>/package.tdm` directly.
- No version selection: the manifest's `require` is loki's, and whatever `loki`
  installed is what resolves.
- No guessing by file name: `redis` is `entry`, never `main.tdm` or `lib.tdm`
  by convention.
