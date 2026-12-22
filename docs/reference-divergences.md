# Names this runtime does not have, and why

A door can be missing for two reasons, and only one of them is a gap. If a name
would answer exactly as the reference does, it belongs in the table rows and a
case — that is what `Object.is`, `Array.of`, `String#search` and the rest of
`docs/` worth of doors are. If it would answer *differently*, adding it under
the reference's name is how a divergence gets discovered by a user instead of
by us.

This note is the second list: every name considered and deliberately not added,
one section per group, with what the reference answers and what this runtime
answers instead. Read it before "fixing" any of them by copying the name.

Each section states a behaviour, not an opinion: the point is that the *value*
a program computes would differ, so a compatibility name would be a lie.

This note is a claim about a tree, so it is struck the moment the tree moves: a
name that lands later leaves its section in the same PR that adds it, the way a
case number leaves `tests/README.md`. `Array#toLocaleString` and
`Object.getOwnPropertyDescriptor` both sat below after they had shipped, which
made this list say a name was forbidden while the runtime answered it.

## Collation

`String#localeCompare`, `String#toLocaleUpperCase`, `String#toLocaleLowerCase`.

The reference's `localeCompare` is collation, not comparison: it is not `<`.
Same input, two different answers:

| Expression | The reference | This runtime |
| --- | --- | --- |
| `"a".localeCompare("B")` | `-1` | `"a" < "B"` is `false` |
| `"ä".localeCompare("z")` | `-1` | `"ä" < "z"` is `false` |
| `"i".toLocaleUpperCase()` | `"I"` (default locale) | `"i".toUpperCase()` is `"I"` — but a Turkish locale makes it `"İ"` |

So `localeCompare` cannot be spelled with the operators this language has, and
a name that returned code point order would sort `"B"` before `"a"` where the
reference sorts `"a"` first. `toLocaleUpperCase`/`toLocaleLowerCase` are
locale-tailored in the reference and have no locale here.

`String#toLocaleString` and `Array#toLocaleString` *do* exist: with no locale
argument the reference defers to each element's own `toString`, which is
`join(",")` for an array, and this runtime answers that, pinned by
`tests/cases/1019-tolocalestring.tdm` and compared against node by
`956-tolocalestring`. The divergence left is the element whose `toLocaleString`
is not its `toString`: in the reference's default locale a number groups its
digits, so `[1000, 2000].toLocaleString()` is `"1,000,2,000"` there and
`"1000,2000"` here. Hand either form a locale argument and the two answers part
company further, which is why the cases pin the no-argument call only.

What to do if one of these is needed: decide the collation first, then add a
function whose name says which one it is (`compareCodepoints`,
`sortByLocale("en")`), never the reference's name with different behaviour.

## Object integrity

`Object.freeze`, `Object.seal`, `Object.preventExtensions`, `Object.isFrozen`,
`Object.isSealed`, `Object.isExtensible`.

The return values would be right and the behaviour wrong. In the reference a
frozen object refuses a write (`o.a = 2` leaves `1`, or throws in strict mode)
and `Object.isFrozen(o)` answers `true`; here an object accepts writes after
`freeze`, so the pair `freeze` + `isFrozen` would be `isFrozen` lying about a
guarantee the runtime does not enforce. A program that reads "frozen" as
"cannot change" would be silently wrong.

These become addable the day the runtime can mark an object read-only, and not
before. Until then an immutable value is one the program does not expose.

## Prototypes

`Object.create`, `Object.getPrototypeOf`, `Object.setPrototypeOf`, and the
`__proto__` that goes with them.

There is no prototype chain to expose: `Object.keys`, `Object.entries` and
`Object.getOwnPropertyNames` answer for a value's own fields, and class
instances have a declared shape rather than a chain of objects. The reference
answers `Object.getPrototypeOf({}) === Object.prototype` with `true` and
`Object.getPrototypeOf(Object.create(null))` with `null`; neither value exists
here.

## Property descriptors

`Object.defineProperty`, `Object.getOwnPropertyDescriptors`.

`Object.getOwnPropertyDescriptor` exists and answers the reference's four fields
for a plain data property, and `undefined` for a key the value does not own
(`tests/cases/1018-object-descriptor.tdm`, compared against node by
`955-object-descriptor`). The flags are the reference's where the runtime has
something to say: `enumerable: false` and `configurable: false` for an array's
and a string's `length`, and `writable: false` for a string's `length` and for a
character read out of a string.

What is missing is the ability to *set* an attribute. Every field of an object
and of a class instance is enumerable here, so `Object.defineProperty(o, "x",
{value: 1, enumerable: false})` could not be honoured: the reference then hides
`x` from `Object.keys` (`[1, 0, 1]` for the value, key count and name count)
and this runtime has no hidden field.

## An array's own names

`Object.getOwnPropertyNames` answers exactly what `Object.keys` answers, and on
an array that is the indices without `length`: `Object.getOwnPropertyNames([1,
2])` is `["0", "1"]` where the reference answers `["0", "1", "length"]`.
`length` is a property the runtime reads, and one a descriptor reports, but it
is not among the names this walk yields.
`tests/cases/1032-getownpropertynames-is-keys.tdm` pins the sameness on a plain
object and names this as the one place the two names can be told apart.

## Iteration

The user-class iteration protocol, and `Symbol.iterator`.

`Array#values`, `Array#keys`, `Array#entries` and the same three on `Map` and
`Set` exist and answer real iterators: a value a program can store, step with
`next()` and walk (`tests/cases/1393-array-values-answers-an-iterator.tdm`
through `1397-set-answers-values-keys-entries`). `next()` answers
`{ value, done }`, an exhausted iterator keeps answering
`{ value: undefined, done: true }`, a pair from `entries()` is an array of two
with the key at position 0, and a Set's entry pairs its element with itself, as
the reference's does.

The container forms answer an **iterator**, not an array. That mattered: they
used to answer arrays, which are walkable here, so `for..of` over one worked and
the difference only showed in the other direction -- `m.keys().join(",")` read a
value the reference does not have, and the cases that leaned on it
(`1300-set-union`, `1301-set-intersection`, `1302-set-difference`) now spread
first, which is what the same program says in the reference.

A class declares itself walkable with a member called `iterate`, which answers
anything the runtime can walk (`tests/cases/1700-a-class-that-defines-iterate-is-walked.tdm`,
and `1701`/`1702` for the two refusals). The absence is a **check** refusal when the
loop's receiver is a class the checker can name, and the same sentence at run time when
it cannot (`tests/cases/1710-a-walk-refuses-the-class-it-can-name.tdm`,
`1711-a-union-reaches-the-run-time-refusal.tdm`, `1712-an-unnameable-value-reaches-the-run-time-refusal.tdm`,
and `1713-a-subclass-walks-what-its-parent-iterates.tdm` for the control): a class whose
parent declares `iterate` counts as declaring it, and a union or an `any` is left to the
loop, because refusing there would be the compiler guessing.

That is a **decision** rather than the reference's spelling: the reference keys iteration with `Symbol.iterator`, this
language has no `Symbol`, so the member name is the whole protocol. A class
ported from the reference renames its member; a class here that has an
`iterate` for some other purpose becomes walkable, which is why the name is
documented rather than discovered.

The difference that cannot be closed is the protocol, not the shape: this
language answers "can this be walked" with one function (`tandem_is_iterable`)
that `for..of`, spread and `Array.from` all ask, an iterator is iterable
because that function says so, and its `next` is an ordinary member -- so
`it[Symbol.iterator]` is not a call that can be written in either direction.

## Grouping

`Object.groupBy` and `Map.groupBy` both landed, and both answer as the reference
does: the callback's answer is the key, a string property for the object form and
the callback's own value for the `Map` form, so `Map.groupBy([1, 2], n => n)` keys
on the number `1` rather than on `"1"`.

## A function's own name and length

`builtin.length`, `builtin.name`.

A closure's length and name are recorded, so `f.length`, `f.name`, a method used
as a value and a bound function all answer what the reference answers. A builtin
carries neither: `Math.max.length` is `2` in the reference and `Math.max.name` is
`"max"`, and nothing here records either. Reading one raises
`Type error: a builtin's length is not recorded` rather than answering a number
this runtime invented, because a wrong number is worse than a refusal.

## A zone's name in Date#toTimeString

`Date#toTimeString`'s zone name.

The offset, the clock and the shape are the reference's. The name in parentheses
is libc's abbreviation (`UTC`, `PKT`, `EST`, `EDT`) where the reference spells the
zone out (`Coordinated Universal Time`, `Pakistan Standard Time`, `Eastern
Daylight Time`). There is no long-name table here and the short one comes from
tzdata, so a program that compares the whole string against the reference's will
differ in exactly that parenthesis.

## Instance forms

`obj.isPrototypeOf(k)`.

`obj.hasOwnProperty(k)` and `obj.propertyIsEnumerable(k)` exist and answer as
the reference does for an object, an array and a class instance: an own field is
own, a class's method is not, and an array's `length` is owned and not
enumerable (`tests/cases/1392-instance-forms-answer-own-fields.tdm`). They are
looked up only where a member read or a call has already missed, so no value
carries a method table and nothing weighs more until one of the two names is
asked for.

`isPrototypeOf` is absent, and it is a decision rather than a gap: its receiver
is a prototype object, this language has no such value -- `Parent.prototype` is
not a name that can be written -- so every pair would answer `false` where the
reference can answer `true`.

## A regexp match result as JSON

`JSON.stringify` of the value `String#match`, `RegExp#exec` and `String#matchAll`
hand back.

The value is a `Result` here rather than an array: it carries its captures and
the index, input and group count as tagged fields, and `JSON.stringify` writes
those fields. A match of `/(b+)/` in `"abbc"` is written

    {"0":"abbc","1":"bb","length":2,"index":1,"input":"xabbc","groupCount":1,"match":"abbc"}

where the reference writes `["abbc","bb"]`.

Everything a program reads off the value answers as the reference does --
`m[0]`, `m[i]`, `m.index`, `m.input`, `m.length` -- so the difference is only in
the JSON text of the whole value. Closing it means the tag writing itself as an
array, which is a decision about that tag and not a missing name; a case that
demanded array equality would be quietly redesigning it. Recorded so the
difference is a decision on the page rather than an omission.

## A number in a base that is not a power of two

`Number#toString(radix)` for a fraction, and for a value past 2^53, in a base that
is not a power of two.

A double is a binary number, so in base 2, 4, 8, 16 and 32 it ends: `(255.5)` in
base 16 is exactly `ff.8`, and this runtime writes that, integers up to 2^127
included. In base 3 the same value repeats forever, and the reference answers the
shortest string that reads back as the same double -- for 10^21 in base 36 that is
`5v1j4f4ds7c000`, thirteen digits, where the exact expansion is
`5v1j4f4ds79m9s`. Writing the exact expansion there would be a different number in
a shorter-looking form, so the two cases above keep the base ten form
(`1e+21`) until this runtime can do the shortest-round-trip search itself.

## A derived key is a hex string

The host `crypto` surface answers a **hex string** where the reference answers a
`Buffer`: `crypto.pbkdf2Sync("password", "salt", 1000, 32, "sha256")` and
`crypto.hkdfSync("sha256", ikm, salt, info, 42)` produce the reference's own bytes,
written as hex, the way every digest in this runtime already answers
(`tests/cases/1720-crypto-answers-the-reference-names.tdm` compares them against
the hex the reference produces for the same inputs). There is no `Buffer` here,
and a byte string that is hex end to end is the shape the rest of this surface
already uses.

The names the reference has that this surface does not answer are the ones that
need a **second object** rather than a value: `createHash`, `createHmac`,
`createCipheriv`, `createSign`, `generateKeyPair`, the key and `DiffieHellman`
classes, `scrypt`, and the prime search. Those are streams and key objects, not
members, so they are absent rather than faked; `getHashes()` answers the digest
names the calls above accept, not the reference's full list.

## An object's integrity cannot change, so the three predicates are constants

The reference asks three questions about an object's integrity and answers them
from the object's state: `isFrozen`, `isSealed`, `isExtensible`. Nothing in this
language can change that state — there is no `freeze`, no `seal`, no
`preventExtensions`, and no property write for them to prevent — so every answer
here is a **constant**, and it is the answer an object has rather than a stub:

| call | answer | because |
| --- | --- | --- |
| `Object.isFrozen(o)` | `false` | nothing here can freeze an object, so no object is frozen |
| `Object.isSealed(o)` | `false` | the same, for sealing |
| `Object.isExtensible(o)` | `true` | nothing prevents a field being added |

**A program that branches on these is branching on nothing.** That is the fact
worth writing down: the calls exist so reference code that reaches for them runs
and reads the same way it does there, and the one behaviour a caller can still
rely on is the one the table states. `tests/cases/1760-the-integrity-predicates-are-constants.tdm`
pins all three, and pins the field it adds afterwards still arriving, so a later
change cannot quietly make `isFrozen` answer `true` because a port looked
happier with it.

Two gaps this leaves, both deliberate rather than pending:

- **A primitive.** The reference answers `true`, `true` and `false` for a
  primitive, because a primitive has no integrity to change. Here the answer is
  the constant, which is the same answer an object gets. A program that asks
  these questions about a number is asking about something that cannot differ.
- **The rest of the reference's `Object` statics.** `getPrototypeOf`,
  `setPrototypeOf`, `defineProperty`, `defineProperties`, `create` and
  `getOwnPropertySymbols` describe a prototype chain and a property-definition
  surface this language does not have (there is no `Symbol`), so they are absent
  rather than faked. `getOwnPropertyDescriptors` is present because it is pure
  reflection over the keys `Object.keys` already answers.

## A file URL is this runtime's parsed URL object, not a URL class

`url.pathToFileURL(path)` answers the object `url.parse` answers — `href`,
`protocol`, `host`, `hostname`, `port`, `pathname`, `search`, `hash` — where the
reference answers a `URL` instance. There is no `URL` class here (the host object
`URLSearchParams` is a constructor, `URL` is not), so the answer is the shape
every other URL in this runtime has, and `url.fileURLToPath` takes either that
object or the string.

The names in the reference's `url` module that stay absent, and what each would
need:

- `URL` and `Url` — a class with methods (`searchParams`, `toString`,
  `toJSON`) hanging off an instance. `URLSearchParams` exists because it is a
  collection; `URL` is a class this language has no place for yet, and
  `url.parse` answers the same fields as a plain object.
- `URLPattern` — the path-to-regexp surface plus a `URL` to match into.
- `resolveObject` — RFC 3986 relative-reference resolution over two parsed
  objects. `url.resolve` is deprecated in the reference and is not here either;
  what a program needs from it, it gets from `url.parse` and `url.format`.
- `domainToASCII` and `domainToUnicode` — IDNA. That is not punycode alone
  (`xn--` is the last step of a label-to-ASCII map with its own normalisation),
  and nothing in this tree does it; a name that needs it is a name this runtime
  cannot answer for.
- `fileURLToPathBuffer` — a `Buffer`. The path form answers a string, and there
  is no `Buffer` here.

## A header's validity is one question with two spellings

`http.isValidHeaderName(name)` and `http.isValidHeaderValue(value)` answer a
boolean where this tree's `validateHeaderName` and `validateHeaderValue` raise.
The two spellings now run the **same character test** — the predicate answers it,
the validator raises its sentence when the answer is no — so a program cannot be
told a header is fine and then have it refused at send time, or the reverse.
`tests/cases/1780-the-header-validity-questions-answer.tdm` asserts that
agreement input by input rather than asserting the two tables separately.

Two shapes the reference has and this does not answer:

- `isValidHeaderValue(value, options)` — the second argument names a **relaxed**
  validation mode. This runtime has one mode, so the call takes one argument and
  a second is a compile error rather than a mode read and ignored.
- `isValidHeaderName(1)` — the reference throws `ERR_INVALID_ARG_TYPE` for a name
  that is not a string; here the argument is typed, so it is a compile error.

The rest of the reference's `http` module stays absent, and each needs a class
this tree does not have: `Agent`, `ClientRequest`, `IncomingMessage`,
`OutgoingMessage`, `Server`, `ServerResponse`, `createServer` and the
`WebSocket`/`CloseEvent`/`MessageEvent` trio. `websocketMask`/`websocketUnmask`
are byte functions over a `Buffer`, and there is no `Buffer` here.

## Already decided elsewhere

These are divergences that already have a home, listed so this note is not read
as the whole list:

- String positions and lengths count **code points**, so `"😀a".indexOf("a")`
  is `1` where the reference answers `2`. See `docs/string-semantics.md`.
- An error's class is its `name` on both paths. A caught runtime error answers
  `e.name` with the class it was raised as -- `"RangeError"` for
  `String.fromCodePoint(1114112)`, `"SyntaxError"` for `JSON.parse("{oops")` --
  `e is RangeError` holds, and an error a program constructs reads the
  same way, so both `String(e)` forms are `"RangeError: <sentence>"`. What is this
  language's own is the **wording of the sentence** after the colon: cases pin the
  sentence they were given (`"Invalid code point 1114112"`), not the reference's.
- **Bounds-checked indexing is deliberate, and it is fatal rather than catchable.**
  `arr[5]` on a three-element array stops the program with
  `Range error: array index 5 is out of bounds for an array of length 3` where the
  reference answers `undefined` and carries on. That is the safety property this
  language chose, not an omission: an index that is not in the array is a mistake
  in the program here, so it is refused rather than read as `undefined`, and it is
  refused the way the language refuses a broken type -- the program ends with a
  message naming the line, rather than a `try` being able to swallow it.
- There is no coercion, so the whole class of reference globals that coerce
  (`isNaN("abc")`, `Number("")`) has no counterpart. `Number.isNaN` and
  `Number.isFinite` answer for numbers only, and their bare names are
  deliberately undefined. The same rule reaches a method's index:
  `"AB".charCodeAt("1")` answers the **first** character here and the second in
  the reference, because the index is a number or it is not, and a non-number is
  answered the way `NaN` is rather than converted from a string. Cases 1281 and
  1803 pin the range rule and the boxed index on that reading.
