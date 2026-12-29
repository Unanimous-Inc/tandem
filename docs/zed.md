# Tandem in Zed

Zed gets Tandem support from two pieces: the
[zed-tandem](https://github.com/Unanimous-Inc/zed-tandem) extension for the
language itself (highlighting, brackets, folds, indentation, outline, snippets,
diagnostics, quick fixes, hover, go-to-definition, references, document
symbols, signature help, inlay hints, rename, document highlights, completion,
document links and formatting through `tdm-lsp`), and this repository's
`.zed/tasks.json` for the commands that build, run and test Tandem.

## The extension

The extension lives in
[Unanimous-Inc/zed-tandem](https://github.com/Unanimous-Inc/zed-tandem). Until
it is published to the Zed extension registry, install it as a dev extension:

1. Clone the repository:

   ```fish
   git clone https://github.com/Unanimous-Inc/zed-tandem ~/Projects/zed-tandem
   ```

2. In Zed, run the **`zed: extensions`** action, click **`Install Dev Extension`**
   and select the clone (the folder with `extension.toml`).

Zed builds the extension with `cargo` for `wasm32-wasip2` and the tree-sitter
grammar from the commit `extension.toml` pins. Rust installed through `rustup`
is the one requirement.

| Feature | What Zed does |
| --- | --- |
| Highlighting | keywords, types, functions, properties, literals, operators, builtins, `extern`/`unsafe`, `kind`/`is`, qualified types and accessors |
| Brackets and indentation | bracket matching, rainbow brackets and bracket-driven indentation, with `case`/`default` labels one level in from `switch` |
| Folds | every bracketed body and list, a multi-line template string and a block comment that spans lines |
| Outline | the outline panel and symbol search, including `extern` declarations |
| Snippets | 29 snippets: `fn`, `afn`, `fnc`, `main`, `class`, `interface`, `enum`, `type`, `const`, `let`, `if`, `ifelse`, `for`, `forof`, `forin`, `while`, `switch`, `try`, `import`, `export`, `extern`, `externload`, `unsafe`, `defer`, `println`, `assert`, `kind`, `is`, `arrow` |
| Diagnostics | `tandem check` errors and `tandem lint` warnings through `tdm-lsp` |
| Quick fixes | rename an unused binding to `_name`, insert a missing `;` at the end of the previous line |
| Hover and definition | the declaration of the name under the cursor, or the member after a `.`, in the same file or in the file an import names |
| Type definition | the declaration of the type a symbol names: its annotation, the type it is built with `new`, or the class, interface, enum or type itself |
| Implementation | the classes that implement the interface under the cursor, or each implementing class's member of the same name |
| References and highlights | every use of the name under the cursor, in the current file and across imports; the declaration is a write and each use a read |
| Document symbols | top-level functions, classes, interfaces, enums, types, externs, `let`/`const` bindings and function parameters |
| Workspace symbols | every top-level declaration in the workspace's `.tdm` files, filtered by the query |
| Signature help and inlay hints | the callee's signature with the active parameter, and parameter names at call sites |
| Rename and imports on rename | a local binding or parameter in the current file, a named import in both files, an alias or default import only in the current file; renaming or moving a `.tdm` file rewrites import source strings in the workspace |
| Completion | declarations in scope, imported bindings and Tandem keywords, after a `.` the receiver type's members, and import paths and exported names inside an import |
| Document links | each import source string links to the imported file, resolving `.tdm` and directory-index imports |
| Semantic tokens | every identifier classified as the declaration it names, with `declaration` and `readonly` modifiers (off by default; set `semantic_tokens` to `combined` or `full`) |
| Text objects | Vim mode: `af`/`if` function, `ac`/`ic` class, interface or enum, `gc` comment |
| Run button | a gutter run button next to `fn main` that runs the task tagged `tandem-run` |
| Formatting | `tdm-lsp` formats through `tandem fmt`, on save when `format_on_save` is on |

Diagnostics and formatting come from `tdm-lsp`, the language server in
[tandem.nvim](https://github.com/Unanimous-Inc/tandem.nvim)'s `bin/`. Install it
with that repository's `scripts/install.fish`, which links `tdm-lsp` and
`tdm-fmt` into `~/.local/bin`; the extension looks for `tdm-lsp` on the
worktree's `PATH` and accepts `TANDEM_LSP` as an override. `tdm-lsp` runs
`tandem check`, `tandem lint` and `tandem fmt`, so the compiler has to be on
`PATH` (or named by `TANDEM_BIN`).

To format on save, add this to Zed's `settings.json` (`zed: open settings`):

```json
{
  "languages": {
    "Tandem": {
      "format_on_save": "on"
    }
  }
}
```

### Settings

The extension honors Zed's `lsp.tdm-lsp` settings (`zed: open settings` opens
the file). Every field is optional:

```json
{
  "lsp": {
    "tdm-lsp": {
      "binary": {
        "path": "/home/YOU/.local/bin/tdm-lsp",
        "arguments": [],
        "env": {
          "TANDEM_BIN": "/home/YOU/.local/bin/tandem"
        }
      },
      "initialization_options": {},
      "settings": {}
    }
  }
}
```

- `binary.path` names the server to run and wins over `TANDEM_LSP`, `tdm-lsp`
  on `PATH` and the downloaded copy. Give an absolute path; `~` is not
  expanded.
- `binary.arguments` replace the server command's arguments; they are not
  appended. With the downloaded copy the command is `node <script>`, so the
  extension refuses a non-empty list; install `tdm-lsp` on `PATH` or set
  `binary.path` to pass arguments.
- `binary.env` is merged over the worktree's shell environment, so it can set
  `TANDEM_BIN` or anything else the server reads.
- `initialization_options` are sent to the server in `initialize`.
- `settings` are returned as the server's workspace configuration.

Without `binary.path`, the extension looks for `TANDEM_LSP`, then `tdm-lsp` on
the worktree's `PATH`, then downloads `bin/tdm-lsp.mjs` from tandem.nvim at the
commit it pins, checks it against the pinned sha256 and runs it with Zed's
Node. With the downloaded copy it also runs `tandem --version` and refuses a
compiler that is not Tandem 4.13.0.

## Project tasks

`.zed/tasks.json` in this repository defines the tasks Zed offers when the
checkout is open. Run the **`task: spawn`** action (`alt-shift-t` on Linux by
default) and pick a task; **`task: rerun`** (`alt-t`) repeats the last one.

| Task | Runs | What it does |
| --- | --- | --- |
| `tandem: build compiler` | `make` | builds `bin/tandem` from this checkout |
| `tandem: run current file` | `bin/tandem run "$ZED_FILE"` | compiles and runs the open `.tdm` file; the gutter run button next to `fn main` runs this task |
| `tandem: build current file` | `bin/tandem build "$ZED_FILE"` | compiles the open file to a native binary beside it |
| `tandem: check current file` | `bin/tandem check "$ZED_FILE"` | typechecks the open file and reports diagnostics |
| `tandem: format current file` | `bin/tandem fmt "$ZED_FILE"` | rewrites the open file in the canonical layout |
| `tandem: lint current file` | `bin/tandem lint "$ZED_FILE"` | reports unused or unreachable code in the open file |
| `tandem: test cases` | `bin/tandem test` | runs the case suite (`tests/run.sh`) |
| `tandem: test tooling` | `make test-tools` | runs the tooling checks (`tests/tooling.sh`) |
| `tandem: test docs` | `make test-docs` | checks the documented facts and Tandem blocks (`tests/docs.sh`) |
| `tandem: test suite` | `make test` | runs the full suite |
| `tandem: run examples` | `make examples` | runs the examples and builds the demos |
| `tandem: bench` | `make bench` | runs the C-control benchmark table |

The current-file tasks save the buffer first (`"save": "current"`), so the
compiler reads what is on screen. The tasks call `bin/tandem`, the compiler
built from this checkout; run `tandem: build compiler` first.

The `tandem: run current file` task carries the `tandem-run` tag. The
[zed-tandem](https://github.com/Unanimous-Inc/zed-tandem) extension ships
`languages/tdm/runnables.scm`, which marks `fn main` as runnable, so Zed shows
a run button in the gutter next to `fn main` in a `.tdm` file; clicking it runs
the task tagged `tandem-run` on the open file. Only a function named `main` is
marked.

### Using the tasks in your own project

A project outside this checkout has no `bin/tandem`; copy the file tasks into
your project's `.zed/tasks.json` and use `tandem` from `PATH` (or an absolute
path to the compiler):

```json
[
  {
    "label": "tandem: run current file",
    "command": "tandem",
    "args": ["run", "\"$ZED_FILE\""],
    "save": "current",
    "allow_concurrent_runs": true,
    "tags": ["tandem-run"]
  },
  {
    "label": "tandem: build current file",
    "command": "tandem",
    "args": ["build", "\"$ZED_FILE\""],
    "save": "current"
  },
  {
    "label": "tandem: check current file",
    "command": "tandem",
    "args": ["check", "\"$ZED_FILE\""],
    "save": "current"
  },
  {
    "label": "tandem: format current file",
    "command": "tandem",
    "args": ["fmt", "\"$ZED_FILE\""],
    "save": "current"
  },
  {
    "label": "tandem: lint current file",
    "command": "tandem",
    "args": ["lint", "\"$ZED_FILE\""],
    "save": "current"
  }
]
```

## Snippets

The extension ships 29 Tandem snippets. Type a prefix in a `.tdm` buffer and
pick the snippet from the completion menu; Tab moves through the placeholders.

| Prefix | Snippet |
| --- | --- |
| `fn` | a named function |
| `afn` | an async function returning a Promise |
| `fnc` | a coroutine function (`fn*`) |
| `main` | the program entry point |
| `class` | a class with a field and a method |
| `interface` | an interface declaration |
| `enum` | an enum declaration |
| `type` | a type alias |
| `const` | a const binding |
| `let` | a let binding |
| `if` | an if statement |
| `ifelse` | an if/else statement |
| `for` | a counted for loop |
| `forof` | a for-of loop over an iterable |
| `forin` | a for-in loop over an object's keys |
| `while` | a while loop |
| `switch` | a switch statement |
| `try` | a try/catch statement |
| `import` | a named import |
| `export` | an export list |
| `extern` | a C function declaration |
| `externload` | a C function bound through dlopen on first call |
| `unsafe` | an unsafe block for calling C functions |
| `defer` | a defer statement |
| `println` | print a value followed by a newline |
| `assert` | assert a condition with a message |
| `kind` | bind the runtime kind of a value |
| `is` | bind an is check against a class |
| `arrow` | an arrow function bound to a const |

## A sample program

```tandem
extern "m" fn cos(radians: f64): f64;

class Point {
  x: f64 = 0;
  y: f64 = 0;

  get length(self: Point): f64 {
    return Math.sqrt(self.x * self.x + self.y * self.y);
  }
}

fn describe(value: any): string {
  if (value is Point) {
    return "point";
  }
  if (kind value === "string") {
    return "string";
  }
  return "other";
}

const p = new Point();
p.x = 3;
p.y = 4;
let c = 0.0;
unsafe {
  c = cos(0.0);
}
println(describe(p), p.length, c);
```

## Checks

`make test-tools` runs the `zed` group in `tests/tooling.sh`: it validates
`.zed/tasks.json` and the task example above with `tests/zed-tasks.mjs` (fields
and enum values Zed accepts, `$ZED_*` variables, Makefile targets, compiler
subcommands, the current-file tasks saving first, the `tandem-run` tag on the
run task and in the example, every label documented here, the extension's
features and settings named here, and the run button named in the README),
then runs the current-file commands on a temporary program. `make test-docs`
compiles the Tandem block above.
