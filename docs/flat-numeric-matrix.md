# The flat numeric matrix idiom

`levenshtein-matrix` builds a `(m+1) x (n+1)` table of doubles with one row
array per line:

```tandem
const d: f64[][] = [];
for (let i = 0; i <= m; i++) {
  const row: f64[] = [];
  for (let j = 0; j <= n; j++) {
    row.push(0);
  }
  d.push(row);
}
```

The emitter recognises that loop (`try_matrix_build_loop` in
`compiler/irgen.c`) and replaces it with one call to
`tandem_matrix_new(rows, cols, fill)`. The runtime carves every row in a single
arena advance: a packed numeric array (header and payload in one block) for a
row of at most 16 cells, two blocks per row above that, filled as it goes.
Each row is still an ordinary numeric array and `d` is still an ordinary array
of those rows, so every later read, write, length and alias behaves as before.

## What has to hold

The recogniser takes the loop only when all of these are true:

- the outer loop is `let i = 0`, `i <= bound` or `i < bound`, `i++`, with a
  side-effect-free bound;
- the body is exactly three statements: a `const row: number[] = []`
  declaration, a `row.push(0)` fill loop of the same counted shape starting at
  zero, and `d.push(row)`;
- the matrix binding is an array of arrays of numbers;
- the row binding is mentioned nowhere else in the function, and the outer
  counter is mentioned nowhere else in the function (an escape, a return, a
  closure, a later assignment all fall back);
- the row's width does not mention the outer counter (a ragged row falls back)
  and the fill value is a numeric literal (a computed fill falls back).

The runtime returns 0 when `rows` or `cols` is fractional, negative or larger
than 2^22, and when the arena has no room for the slab; the emitter's slow arm
then runs the original loop. A count of zero rows or zero cells is built as an
empty matrix, which is what the loop would have left.

## Limits

The idiom is a construction fast path, not a matrix type: reads and writes
still go through the row arrays and their bounds checks. A nested subscript
`d[i][j]` fuses the row and column subscripts in the emitter; see
`docs/nested-array-index.md`. A program that builds
its matrix one row at a time with a different shape, keeps a row after the
loop, or fills rows with something other than zero keeps the general path.
Cases 2544-2547 pin the recognised shape, an escaped row, a ragged row, and a
loop with extra work or a non-zero fill.
