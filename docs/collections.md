# Map and Set keys

Status: **implemented.** Both collections file their keys under one rule, and it
is the same rule the reference uses -- SameValueZero -- rather than `===`.

## The rule

- Two numbers are the same key when they are equal, with **NaN equal to itself**
  and **-0 equal to 0**.
- A string key is the same key when its bytes are equal.
- Everything else is the same key only when it is the same value: two objects
  with equal fields are two keys.
- The order is insertion order, an overwrite keeps a key's place, and a delete
  closes the gap, so a key that is deleted and added again moves to the end.

```tandem
const m = new Map();
m.set(0 / 0, "a");
m.get(0 / 0);   // "a"
m.set(-0, 1);
m.get(0);       // 1 -- one key, not two
```

## Why this note exists

`===` was the comparison once, and it cannot answer `get(NaN)` for a key that
`set(NaN)` stored: the key was filed under a hash and then compared with itself
and lost, so the value was unreachable and `size` counted a key that `has`
denied. The hash has the same requirement in the other direction -- every NaN
has to hash the same, whatever its bit pattern -- or a key would be filed in one
slot and looked for in another.

Cases 1081 (Map) and 1082 (Set) pin the rule in both collections, and
differential 996 pits it against the reference.

`Object.groupBy` answers an object, so its keys are strings and follow the
property rules instead; see "Grouping" in
[`docs/reference-divergences.md`](reference-divergences.md) for the one place
that surface is deliberately incomplete (`Map.groupBy`).
