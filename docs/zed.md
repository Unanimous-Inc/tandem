# Tandem in Zed

Zed gets Tandem support from two pieces: the
[zed-tandem](https://github.com/Unanimous-Inc/zed-tandem) extension for the
language itself (highlighting, outline, snippets, diagnostics and formatting
through `tdm-lsp`), and this repository's `.zed/tasks.json` for the commands
that build, run and test Tandem.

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

The extension ships Tandem snippets (`fn`, `class`, `interface`, `enum`,
`type`, `if`, `for`, `switch`, `try`, `extern`, `unsafe`, `println` and more).
Type a prefix in a `.tdm` buffer and pick the snippet from the completion menu;
Tab moves through the placeholders.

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
subcommands, the current-file tasks saving first, and every label documented
here), then runs the current-file commands on a temporary program. `make
test-docs` compiles the Tandem block above.
