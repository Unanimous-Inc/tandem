# Array callbacks: what `reduce` and `reduceRight` do not receive

Status: **implemented.** This note exists because the array surface is
inconsistent about callback arguments in exactly one place, on purpose.

## The two shapes

| Method | Callback arguments |
| --- | --- |
| `map`, `filter`, `forEach`, `some`, `every`, `find`, `findIndex`, `findLast`, `findLastIndex`, `sort`, `flatMap` | `(value, index, array)` |
| `reduce`, `reduceRight` | `(accumulator, value, array)` |

The folds **do not receive an index**. That is a deviation from JavaScript,
where both folds pass `(accumulator, currentValue, currentIndex, array)`, and
it is deliberate: the folds shipped first and were documented without an index,
so `reduceRight` was added tonight with the same `(accumulator, value, array)`
shape rather than half the pair getting a new argument.

## If you are here to fix it

Give `reduce` its index argument and `reduceRight` gains it in the same commit,
with `reduceRight`'s index counting from the end exactly as JavaScript does
(`array.length - 1` downwards). Changing one of the pair alone would make the
two folds disagree about their own callback, which is worse than disagreeing
with JavaScript in a documented place.

## Other fold behaviour

- An empty array with no initial value is a **panic**, not a throwable: the
  program ends with `Reduce of empty array with no initial value`. `reduce` and
  `reduceRight` behave identically here, and cases `883`/`884` pin both.
- An initial value of a different type from the elements is allowed; the
  accumulator is whatever you pass.
- Neither fold mutates the array.

## `flat`'s depth

`flat()` unfolds one level. `flat(n)` unfolds `n` levels, `flat(0)` and a
negative depth are a copy with nothing unfolded, a depth past the nesting is
every level, and `flat(Infinity)` is the same as a depth past the nesting. A
depth that is not a whole number truncates toward zero the way an index does, so
`flat(1.9)` is one level.

The depth used to be ignored: the method unfolded one level whatever it was
asked for, so `flat(0)` flattened where it had to copy and `flat(2)` left a
level nested. Both readings are asserted in case 1080, which is written on
lengths rather than on a joined string because a join renders a nested level the
same way it renders a flattened one.
