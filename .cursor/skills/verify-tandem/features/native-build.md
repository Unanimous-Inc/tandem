# Native build

`bin/tandem build FILE.tdm -o OUT` writes a native executable; running `OUT`
does not involve the compiler any more.

## Sub-features

- Optimisation levels `-O0` … `-O3` (default `-O3`).
- `--keep` leaves the generated `.ll` next to the binary.
- Parallel backend (`TANDEM_JOBS`) for large programs.

## How to get to it (user POV)

`bin/tandem build examples/01-hello.tdm -o /tmp/hello && /tmp/hello`

## Driving it with the tandem CLI

```sh
mkdir -p /tmp/verify-tandem-build
bin/tandem build examples/01-hello.tdm -o /tmp/verify-tandem-build/hello
test -x /tmp/verify-tandem-build/hello && echo "binary exists"
/tmp/verify-tandem-build/hello
echo "exit=$?"
```

## Gotchas

- The binary links the cached runtime; a stale cache is rebuilt from the
  runtime sources' hash, so no manual cache clearing is needed.
- `--keep` writes `OUT`'s `.ll` beside the binary; remember to clean it up.
