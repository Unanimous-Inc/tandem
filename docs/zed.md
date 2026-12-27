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
