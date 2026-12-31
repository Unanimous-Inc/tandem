# Tandem

## Supporters

<a href="https://sentry.io"><img src="docs/assets/sentry-wordmark-light.png" width="200" alt="Sentry"></a>

Sentry supports Tandem with error and performance monitoring.

![OSS Club · Winter ’27](./oss-club-dark.svg)

---

A small, TypeScript-flavoured language that compiles to **native code**: one
binary, no VM. The compiler and the runtime are both written in C, and the
runtime — values, strings, arrays, closures, classes, coroutines, promises and
the event loop — is linked into every program.

```tandem
class Order {
  items: string[] = [];
  total: f64 = 0;

  add(self: Order, name: string, price: f64): void {
    self.items.push(name);
    self.total += price;
  }

  get count(self: Order): f64 { return self.items.length; }
}

const order = new Order();
order.add("book", 30);
order.add("lamp", 62);
println(order.count + " items, total " + order.total);   // 2 items, total 92
```

## Install

One command for every machine a release builds for:

```sh
curl -fsSL https://github.com/Unanimous-Inc/tandem/releases/latest/download/install.sh | sh
```

| Platform | Build |
| --- | --- |
| Linux | x86-64 |
| macOS | Apple silicon (arm64) |
| macOS | Intel (x86-64) |

`install.sh` reads the machine it runs on and downloads that machine's archive
from the latest release, checks it against the release's `SHA256SUMS`, refuses
to install on a mismatch, and puts the compiler in `lib/tandem/tandem` beside
its runtime sources in `lib/tandem/runtime`, with a launcher in `bin/tandem`.
The release attaches the same script the repository carries.

The Linux archive carries its own `clang`, `ld.lld` and the LLVM libraries they
load, and links on the LLVM backend go through that `ld.lld`. The own backend
links with GNU `ld` from binutils unless `TANDEM_LLD` names another linker.
The macOS archives use the Xcode command-line tools' `clang`.

From a checkout, `make` builds `bin/tandem` and, on Linux, writes the runtime's
prebuilt objects with the host C compiler (needs `cc`, `make` and `clang`);
`make test` runs the suite and `make test-docs` checks the documentation
against the compiler.

## Zed

The [zed-tandem](https://github.com/Unanimous-Inc/zed-tandem) extension adds
Tandem highlighting, brackets, folds, indentation, an outline, snippets,
diagnostics, quick fixes, hover, go-to-definition, references, document
symbols, signature help, inlay hints, rename, document highlights, completion,
document links and formatting through `tdm-lsp`, plus a gutter run button next
to `fn main`. This repository ships `.zed/tasks.json` with project tasks for
building the compiler, running, building, checking, formatting and linting the
current file, and running the test suites, examples and benchmarks; the
`tandem: run current file` task carries the `tandem-run` tag the run button
uses. Open the checkout in Zed and run the `task: spawn` action (`alt-shift-t`
on Linux by default); [docs/zed.md](docs/zed.md) lists every task, the
extension's features and settings, and shows how to copy the file tasks into
your own project.

## Documentation

- [SPEC.md](SPEC.md) — the language specification: types, syntax, traps,
  diagnostics and the standard library index. Every Tandem block in it is
  compiled by `make test-docs`.
- [docs/](docs/) — reference and design notes, from
  [string semantics](docs/string-semantics.md) and
  [collections](docs/collections.md) to [networking](docs/net-http.md),
  [filesystem](docs/filesystem.md), [tooling](docs/tooling.md) and
  [formats](docs/formats.md) (TOON, the preferred default, beside JSON, the
  [streaming JSON reader and writer](docs/json-stream.md) and the rest of the document
  family), the [db table API](docs/db-api.md) over
  SQLite and PostgreSQL and [durable connections](docs/durability.md),
  [routing and middleware](docs/web-router.md),
  [HTML templates](docs/web-template.md), the
  [application layer](docs/web-framework.md) (`tandem new webapp` scaffold)
  and the [development server and production build](docs/web-dev.md)
  (`tandem web dev`, `tandem web build`, with fingerprinted assets, precompressed gzip and content-hash ETags) for
  server-rendered pages,
  [no-std mode](docs/no-std.md) (core, alloc and std tiers, with the runtime
  left out of a core binary), its [core-binary guide](docs/no-std-guide.md),
  the v5.1 [tiny executable mode](docs/tiny-binaries.md) (the own backend's
  core-tier default; `--tiny` remains accepted), and [reference divergences](docs/reference-divergences.md).
- [docs/zed.md](docs/zed.md) — using Tandem in Zed: the extension, the language
  server, snippets and the project tasks.
- Benchmarks: against `clang -O2` C over 22 workloads, 2 of 22 rows are at or
  under 1.00x and the geomean is 2.076x — see
  [docs/benchmark-results.md](docs/benchmark-results.md).
- [MANIFESTO.md](MANIFESTO.md) — what Tandem is for. MIT licence, see
  [LICENSE](LICENSE).

## No-std builds

A program can declare the runtime tier it needs with `#![no_std]` (the `core`
tier) or build with `--no-std`: scalar arithmetic, control flow and functions
compile to a freestanding binary with no runtime, no collector and no `tandem_`
symbols. The `alloc` tier (`#![tier = "alloc"]` or `--tier alloc`) links the
heap, strings, arrays, classes, closures and the collector, but no files,
sockets, crypto or other std host surface. Calls above the selected tier are
refused with the tier they need named. The measured hello-world sizes, the
alloc arena budget and its exhaustion path are in
[docs/no-std.md](docs/no-std.md).
