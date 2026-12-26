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

| Machine | Install |
| --- | --- |
| Linux x86-64 | `curl -fsSL https://github.com/Unanimous-Inc/tandem/releases/latest/download/install.sh \| sh` |
| macOS, Apple silicon | `brew install unanimous-inc/tandem/tandem` |
| macOS, Intel | `brew install unanimous-inc/tandem/tandem` |

From a checkout, `make` builds `bin/tandem` (needs `cc`, `make` and `clang`);
`make test` runs the suite and `make test-docs` checks the documentation
against the compiler.

## Documentation

- [SPEC.md](SPEC.md) — the language specification: types, syntax, traps,
  diagnostics and the standard library index. Every Tandem block in it is
  compiled by `make test-docs`.
- [docs/](docs/) — reference and design notes, from
  [string semantics](docs/string-semantics.md) and
  [collections](docs/collections.md) to [networking](docs/net-http.md),
  [filesystem](docs/filesystem.md), [tooling](docs/tooling.md) and
  [formats](docs/formats.md) (TOON, the preferred default, beside JSON and
  the rest of the document family), and
  [reference divergences](docs/reference-divergences.md).
- Benchmarks: against `clang -O2` C over 22 workloads, 2 of 22 rows are at or
  under 1.00x and the geomean is 2.08x — see
  [docs/benchmark-results.md](docs/benchmark-results.md).
- [MANIFESTO.md](MANIFESTO.md) — what Tandem is for. MIT licence, see
  [LICENSE](LICENSE).
