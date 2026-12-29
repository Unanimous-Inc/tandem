# The fused nested array subscript

`d[i][j]`, where `d` is an array of arrays and both subscripts are numbers, is
emitted as one chain in `compiler/irgen.c`. Before this path the inner subscript
`d[i]` was a full array read that materialised the row as a boxed value in its
own block and phi, and the outer subscript then indexed that value through a
second full read. Now the emitter checks `i` against `d`'s length, loads the
row's header, checks `j` against the row's length and loads or stores the cell
in the same chain. Nothing about the row changes: it is still an ordinary array
with its own length, bounds check and panic location, so an escaped row and a
later write through it see the same value as before.

## When it applies

The path takes an `N_INDEX` whose object is another `N_INDEX` when:

- neither subscript is optional (`?.` keeps the general chain);
- the base expression's static type is an array whose element type is an array,
  and the inner subscript's static type is that array type;
- both subscript expressions have static type number.

The first subscript uses the same proving as a single-level access: a loop
header hoisted for the base, an index the loop proved in range, or a whole
loop counter (which skips the fractional-value test). The column subscript uses
the row's own header and length every time, because rows of a ragged matrix do
not share a length. The panic for each subscript is emitted at that subscript's
own line and column, with that array's length.

## Limits

This is an addressing change, not a flat matrix: the rows keep their separate
headers, and the row pointer is still loaded from the outer array's payload.
The Levenshtein matrix benchmark's hot loop already holds its two rows in
`prev` and `cur` bindings, so its cells are single-level subscripts and do not
take this path; the measured effect on the five matrix rows is within the run
noise (see `docs/benchmark-results.md`). A nested access whose base is a
function call result or a dynamic value still goes through the general
`tandem_index_get` / `tandem_index_set` path when the static types are not
known.

Cases 2548-2551 pin the shape's values, panic locations, ragged rows, aliases
and left-to-right evaluation order.
