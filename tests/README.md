# Tests

Five suites, one per kind of question. `make test` runs the first three; the
last three have their own targets because they answer narrower questions and
are slower or noisier.

| suite | runner | what it proves |
| --- | --- | --- |
| 2311-2311 | `tests/cases`, a counted loop whose body pushes into more than one array: every receiver is reserved once and the fast arm stores without a capacity test, including an existing buffer, `<=`, a fractional bound, no iterations, three receivers, the same receiver twice and the all-strings join (claimed for case 2311, case 2311 used) |
| cases | `tests/run.sh` | programs do what they say |
| front fuzz | `tests/front-fuzz.sh` | the lexer, parser and checker under ASan/UBSan on random bytes and mutated programs (`make test-front-fuzz`) |
| stdlib fuzz | `tests/stdlib-fuzz.sh` | HTML escaping, URL decoding, router matching and session cookie parsing under ASan/UBSan on adversarial bytes, plus a corpus-seeded front-end pass over `tests/cases` (`make test-stdlib-fuzz`) |
| tooling | `tests/tooling.sh` | `tandem fmt`, `lint`, `check`, `repl`, `pkg`, the Zed project tasks, and the Darwin runtime link gate |
| no toolchain | `tests/no-toolchain.sh` | a std and a `--no-std` program build and run with no C compiler or LLVM tool on PATH; their `DT_NEEDED` names no LLVM library (`make test-no-toolchain`) |
| guard | `tests/guard-tests.sh` | the stack-overflow guard's C paths |
| layout | `tests/layout-tests.sh` | tagged value encoding and struct/tuple/array layouts for the own backend (`make test-layout`) |
| negative | `tests/negative.sh` | the compiler **refuses** bad programs, at compile time |
| differential | `tests/differential.sh` | Tandem and a reference language agree, or differ on the record |
| tiny | `tests/tiny.sh` | the v5.1 tiny writer: the 80-byte constant-exit floor, a write+exit hello, a core program beside its normal build, the own-backend default, `--tiny` compatibility and the std-tier fallback |
| tdm runtime | `tests/tdm-runtime.sh` | the Tandem-written fs/os/process modules match their C twins under `TANDEM_RUNTIME_TDM` |
| own backend | `tests/own-suite.sh` | the eight suites under `TANDEM_BACKEND=own`, and the tally of which pass and the named reason for each failure (`docs/without-llvm.md`) |
| arm64 Mach-O | `tests/arm64-macho.sh` | IR -> arm64 codegen -> Mach-O object for a hello function: `__TEXT,__text`, `__DATA,__const`, symbol order and BRANCH26/PAGE21/PAGEOFF12/UNSIGNED relocations through `tandem objdump` |
| arm64 f64 | `tests/arm64_fp_test.c` via `tests/ir-tests.sh` | expected arm64 words for f64 frame traffic, arithmetic, NaN comparison predicates, conversions, and f64 call arguments |
| local promotion | `tests/opt-promote.sh` | `compiler/opt_promote.c`: non-escaping entry-block allocas become SSA values and phis; escaping, mixed-type and uninitialised slots stay memory |
| own parity ledger | `tests/own-parity-check.sh` | `docs/own-parity.md` lists every suite the own-suite runner knows, names the commit its counts came from, and matches a run tally when one is passed (`tests/tooling.sh own-parity`) |
| leaks | `tests/leaks.sh` | a bounded amount of allocation does not grow `live` |
| pool | `tests/pool-tests.sh` | the worker pool's C interface (`make test-pool`) |
| site docs | `tests/site-docs.sh` | the website's MDX: the frontmatter contract and every Tandem sample (`make test-site-docs`) |
| site audit | `site/scripts/qa-audit.mjs` | the built website in headless Chromium: routes x viewports, the tour keyboard smoke and the SEO pass (`bun run audit` in `site/`) |

## The website's MDX documents

`site/src/content/docs/**/*.mdx` are the pages a reader sees on the site, and
`tests/docs.sh` never reads them. `tests/site-docs.sh` does, with the compiler
this tree built, and runs in the same `docs` CI job.

- **frontmatter** — every page opens with a `---` block carrying `title`,
  `description`, `section` and `order`; none of the first three may be empty;
  `order` is a whole number; and `(section, order)` is unique across the tree,
  so every page has one place in the sidebar. A duplicate names both files and
  lines.
- **blocks** — every ```` ```tandem ```` fence is compiled with
  `bin/tandem check` on a temp `.tdm`. A sample that imports a module the
  reader supplies (`lib/sql/sql.tdm` beside a project) is counted, the way
  `tests/docs.sh` counts a schematic block. Every ```` ```tandem-refused ````
  fence must be refused, and when the sample states the expected diagnostic in
  a `//` comment the compiler's answer must contain that text. A fence that is
  never closed is a failure.

A failure names the page and line and prints what the compiler answered.
`SITE_DOCS_DIR` points the checker at another tree (the self-test does) and
`DOCS_QUIET=1` prints only failures and the tally; a missing
`site/src/content/docs` skips cleanly.

`tests/site-docs-selftest.sh` builds fixture trees: one good page tree that
must pass, a missing directory that must skip, and pages that must fail for a
missing key, non-integer order, empty title, absent frontmatter, duplicate
`(section, order)`, a broken sample, a refused fence that compiles, a refused
fence with the wrong stated message, and an unclosed fence.

`make test-docs` runs `tests/docs.sh`, then `tests/site-docs.sh` and its
self-test; `make test-site-docs` runs the site guard on its own.

## The website's build and browser audit

Compiling the MDX is not the same as the site a reader gets: Astro can build
and the browser still sees a page that overflows sideways, loses its `h1`, logs
a console error or links to a missing URL. The `site` CI job builds `site/`
with bun and then walks the built output in headless Chromium with
`site/scripts/qa-audit.mjs`; `build + test` waits on it, so a regression in
`site/` fails the pull request instead of being noticed by hand. The commands
are in `site/README.md`, and the same chain runs locally as `bun install
--frozen-lockfile && bun run check` inside `site/`.

- **fails the job** — a console error or broken request on a route, horizontal
  overflow, a missing or duplicate `h1`, a broken internal link or anchor, text
  on cobalt under WCAG AA, an interactive control under 40px at 390, any
  failed keyboard step of the onboarding-tour smoke at 1440 or 390, and any
  SEO check: `<title>`, meta description, an absolute canonical matching the
  page path, Open Graph/Twitter tags, an `og:image` 1200x630 PNG in `dist`,
  sitemap membership, `robots.txt`, `noindex` on the 404, and parseable
  JSON-LD.
- **does not check** — screenshots or pixel diffs, GPU rendering, video
  playback, scroll animation, viewports other than 1440x900, 1280x800,
  768x1024 and 390x844, or links that leave the site.

The playwright devDependency in `site/package.json` is pinned so the local and
CI browser match; the job caches `~/.cache/ms-playwright` on that version and
sets `CHROME_PATH` to the installed Chromium.

## Numbering

Case files are numbered from 001 up. Numbers are allocated **per suite**: the
number orders the files inside its own directory and identifies the case in the
runner's output. Two files in different directories may share a number, so a
case is named by its suite and number together (`negative/900`, `cases/900`),
never by the number alone.

Blocks in use:

| block | owner |
| --- | --- |
| 001-899 | `tests/cases`, the functional suite |
| 900-999 | `tests/cases`, later additions (the collector stress cases start at 900) |
| 1000-1009 | `tests/cases`, regex work |
| 1010-1019 | `tests/cases`, the Array/Object/String parity work |
| 1020-1049 | `tests/cases`, the feature wave |
| 1050-1069 | `tests/cases`, the built-in coverage against the reference |
| 1150-1179 | `tests/cases`, the host-builtin surface |
| 1180-1189 | `tests/cases`, regex work (second block, claimed for case 1180) |
| 1250-1259 | `tests/cases`, the string emitter's owned-flag work (claimed for case 1250) |
| 1260-1269 | `tests/cases`, the string emitter's inline append (claimed for case 1260) |
| 1290-1299 | `tests/cases`, the irgen truthiness case renumbered off 1263, the literal-length fold, the number written into a string, and a closure's arguments and identity (cases 1290-1296) |
| 1300-1349 | `tests/cases`, the reference surface: set algebra, `Map.groupBy`, primitive `valueOf`, `Date#valueOf`/`toJSON`, the JSON replacer and reviver, `Promise.resolve` adoption, a member call past six arguments, `Function#call`/`apply`/`bind`, the nine `fs.promises` names, `Function#length`/`#name`, and the `Date` local-zone strings and setters (claimed for case 1300, cases 1300-1340 used) |
| 1350-1399 | `tests/cases`, the same lane, granted 19 Dec: the last two `Date` setters, the differential defects, the wide-literal pair and the start-up probe's successors (cases 1350-1397 used; 1391 `kind-and-is-are-names` pins the two operator words as ordinary names, 1392 `instance-forms-answer-own-fields` the own-property methods, 1393-1395 the array iterator surface, 1396-1397 the map and set forms) |
| 1419-1429 | `tests/cases`, `Array.from`'s iterable arm and its refusals (claimed for case 1419, cases 1419-1423 used) |
| 1600-1609 | `tests/cases`, the shadow stack emitted inline in generated code, then the runtime's allocation work: (cases 1600-1606 used) 1600 a coroutine `yield` and an async `await` keep the frame chain they suspended inside, 1601 the block census staying silent in a default build, 1602 a key shared by two objects still being each object's own, 1603 a map that grows under two references, 1604 a short map answering absent on a tag collision, 1605 a map value surviving a collection and the blocks one object costs, 1606 a key placed from the document's bytes and a key with an escape in it agreeing on what the key is |
| 1700-1709 | `tests/cases`, the user-class iteration protocol as the Captain ruled it (`iterate()` as a member, no keyword): a class that defines it is walked, the absence and non-iterator refusals, and the name staying ordinary (claimed for case 1700, cases 1700-1703 used) |
| 1760-1769 | `tests/cases`, the `Object` statics the reference has that this tree did not: the three integrity predicates, which are constants here because nothing can change an object's integrity, and `getOwnPropertyDescriptors`, which must agree with `getOwnPropertyDescriptor` key for key (claimed for case 1760, cases 1760-1761 used) |
| 1790-1799 | `tests/cases`, the receiver door: the names the compiler's member tables carry that a value whose type the checker cannot name could not reach. 1790 the six array methods plus `toLocaleString` (`lastIndexOf`, `toString`, `toReversed`, `toSorted`, `toSpliced`, `with`), 1791 `valueOf` on a number and a boolean, 1792 `Array.from`, `Array.of` and `Array.fromAsync` through a value typed as the `Array` object, 1793 the refusals — a name the receiver does not carry, and the index `with` refuses — with `tests/receivers.mjs` as the register that keeps the two tables honest (claimed for case 1790, cases 1790-1799 used); 1794-1799 are the parameter-pattern wave: an object pattern and an array pattern binding a parameter, the five positions a parameter list is reached from, what the checker knows about the names a pattern binds, and the two refusals (a rest pattern and an optional pattern) |
| 2111-2111 | `tests/cases`, SQL keywords are upper case in Tandem SQL: SELECT and every upper-case keyword run, a lower-case or mixed-case keyword is refused before the engine sees it with the spelling to write, and a string literal, a quoted identifier and a comment are free (claimed for case 2111, case 2111 used) |
| 2161-2161 | `tests/cases`, `xs.map(x => ...)` with the arrow written at the call site: the emitter builds the loop and calls the arrow's function directly, 2161 holding that shape beside the ones that keep the boxed path -- a closure that captures, a function in a variable, an arrow that reads the index, a value that is not a function (claimed for case 2161, case 2161 used) |
| 2307-2307 | `tests/cases`, `for (let i = 0; i < n; i++) parts.push("abcd")`: the counted loop reserves the room once and each iteration is a store, with the span store and the pending-exception test dropped on that arm -- the values, the length, the all-strings join and the loop shapes (an existing buffer, `<=`, a fractional bound, no iterations) in 2307, renumbered from 2306 after the filter case and this one took the same number from two lanes (claimed for case 2307, case 2307 used) |
| 2323-2323 | `tests/cases`, inline short strings: a string of up to six bytes lives in the Value (tags 0x7FFB for up to five bytes beside a length and an ASCII flag, 0x7FFC for six), overflow/append promotes to a heap Str, length and charCodeAt read the payload, and equality compares content across inline and heap (claimed for case 2323, case 2323 used) |
| 2376-2377 | `tests/cases`, the allocator fast path: 2376 a 20,000-object linked chain allocated through the arena and held across collections; 2377 small numeric and string arrays built, collected and reused through the free lists without losing a value |
| 2560-2560 | `tests/cases`, a whole loop counter with one array subscript keeps its integer mirror: the nbody-shaped single-subscript sum and in-place update, a nested pair loop, a fractional limit and a saved final element (claimed for case 2384, case 2384 used) |
| 2561-2561 | `tests/cases`, a folded negative integer literal assigned to f64 passes the 2^53 exactness window without depending on the host C library: -1, -0, -42 and -2^53 (claimed for case 2561, case 2561 used) |
| 2346-2349 | `tests/cases`, the 32-byte Builder fill tail boundaries: 2346 four-byte literal counts around every 32/16/8/4/2 tail; 2347 one-, two- and eight-byte literal tails; 2348 a fill after existing ASCII and non-ASCII text across growth; 2349 a 4,000-byte fill and clear reuse |
| 2341-2345 | `tests/cases`, the Builder literal-append fill path and its shared-buffer detach: 2341 count, non-zero start, inclusive and fractional bounds, growth and 1/2/4/8-byte literals; 2342 non-ASCII literal, code-point count and a loop of repeated `abcé`; 2343 the fill's text matches the generic append loop for variable and multi-statement bodies; 2344 toString survival, take handover and reuse after a fill; 2345 a heap-backed builder handed out by toString detaches on the next generic append |
| 2680-2682 | `tests/cases`, the C-ABI second slice's declaration checks: 2680 a declared parameter type with no C spelling is refused at compile time, 2681 a declared module call outside `unsafe` is refused, 2682 the module namespace used as a value is refused (claimed for case 2680, cases 2680-2682 used) |
| 2690-2699 | `tests/cases`, S3 closures: 2690 nested functions sharing captured cells, 2691 callbacks and arity tolerance, 2692 closures returned and stored in arrays, 2693 the six-argument closure convention with defaults and rest, 2694 function-value recursion and separate counters (claimed for case 2690, cases 2690-2694 used) |
| 2387-2387 | `tests/cases`, the C-ABI second slice's declaration check: 2387 a string-and-numeric-array declaration typechecks and reaches the loader's ENOPATH for a missing file (claimed for case 2387, case 2387 used) |
| 2683-2685 | `tests/cases`, the C-ABI callback slice: 2683 a callback parameter in an `extern module` declaration is refused, 2684 a callback with a numeric and a string parameter has its return value honored, 2685 a boolean-returning callback decides the branch in the calling function (claimed for case 2683, cases 2683-2685 used) |
| 2350-2354 | `tests/cases`, the front-end sanitizer fuzz: 2350 full-arity Date native setters, 2351 a class with a method frees the ownership checker's seen map, 2352 a failed qualified type name, 2353 an invalid string escape and 2354 an invalid template-expression escape all report their diagnostic without leaking the temporary buffer (claimed for case 2350, cases 2350-2354 used) |
| 2379-2379 | `tests/cases`, the branchless filter: an item is written into the result buffer and the predicate counted after it, so a predicate that keeps none, one or all of the elements still answers the kept items in order, strings keep their all-strings flag through a join, and 500 numbers filtered to the 72 multiples of 7 |
| 2361, 2390 | `tests/cases`, the stdlib text-surface sanitizer fuzz: 2361 malformed signed session cookies are refused before the base64 decoder sees them, and 2390 a correctly signed cookie whose payload is not a JSON object is refused (claimed for cases 2361 and 2390, both used) |
| 2540-2543 | `tests/cases`, the levenshtein-matrix codegen and allocation fast paths: 2540 a numeric ternary over two literals (the edit-distance mismatch cell, both arm orders, fractional arms, a never-true condition), 2541 the zero fill loop's inclusive, fractional, negative and growth bounds and a fill after an existing element, 2542 small packed arrays cut from the arena (numeric rows, mixed string arrays, growth, and a held array across a collection), 2543 the full edit-distance matrix on ASCII and non-ASCII pairs (claimed for case 2540, cases 2540-2543 used) |
| 2480-2483 | `tests/cases`, the corpus-seeded front-end sanitizer fuzz: 2480 the annotation table is released after checking, 2481 constant-folded NaN and infinity are classified without casting them to an integer, 2482 the shortest-number formatter's buffer outlives its digit scan, and 2483 an infinite enum member literal is refused instead of cast (claimed for case 2480, cases 2480-2483 used) |
| 2324-2330 | `tests/cases`, the memory-safety audit: 2324 a `cstring` builtin (`cstr`/`cstrText`/`cstrFree`) is refused outside `unsafe { }`, 2325 malformed YAML keys and a bare `---` document are refused instead of overflowing, 2326 a huge `padStart`/`padEnd` target is a RangeError, 2327 deeply nested JSON/TOML/TOON/YAML input is refused at the depth bound, 2328 a deeply nested regular expression is refused, 2329 a cyclic `flat` is a range error, 2330 a line that starts with `#` but is not an ATX heading renders as paragraph text instead of hanging (claimed for case 2324, cases 2324-2330 used) |
| 2333-2333 | `tests/cases`, packed small-array allocation: a small array's header and payload share one block; length, reads, index writes, growth past the packed capacity, a string join, a collection after many short arrays, and a grown string array that must trace its moved payload through a forced collection (claimed for case 2333, case 2333 used) |
| 2336-2340 | `tests/cases`, the host-surface fuzz pass: 2336 TOON round trips and malformed documents, 2337 malformed `.cr` containers with truncated headers, forged index lengths, zero-length block records and wrapping block offsets, 2338 template nesting past 128 blocks refused at compile time, 2339 malformed WebSocket frames throw instead of exiting, 2340 space-only YAML lines parse as blank instead of writing before a zero-size line buffer (claimed for case 2336, cases 2336-2340 used) |
| 2313-2313 | `tests/cases`, canonical NaN and signed zero in the Value representation: every NaN becomes one quiet NaN, `Object.is` sees it, and `-0` keeps its sign through arithmetic and parsing while comparing equal to `0` under `===` (claimed for case 2313, case 2313 used) |
| 2314-2314 | `tests/cases`, the immediate-integer boundary: exact arithmetic up to 2^47-1, promotion to a double at 2^47, and division answering a double whose whole results still compare equal to integers (claimed for case 2314, case 2314 used) |
| 2331-2332 | `tests/cases`, the codegen work for branchless selects and integer loops: 2331 a numeric ternary and the min/max conditional assignment lowered to a bit-select of the two doubles, with NaN, signed zero, side-effecting arms, a fractional bound and the reversed comparison, and 2332 a guard-proved loop counter carried as i64 through the condition, the step and the subscripts, with the double fallback for a fractional limit, a fractional start, an assigned counter and a huge limit (claimed for cases 2331-2332, both used) |
| 2315-2318 | `tests/cases`, the numeric widths: 2315 the ten type names compile/bind and arithmetic answers the common width with division always f64, char holds one scalar and widens to string; 2316 a u8 binding refuses 256 at the run-time boundary naming type and value; 2317 char refuses two code points at a runtime door; 2318 Builder appends a char (claimed for cases 2315-2318, all four used) |
| 2319-2319 | `tests/cases`, a project `.env` loaded at start-up into the `env` view: its values show through `env.get`/`env.has`/`env.all`/`env.NAME`, `.env.example` is never loaded, a real environment variable wins, the project-root `.env` loads with the working directory taking precedence, and a malformed line is skipped with nothing on stderr (claimed for case 2319, case 2319 used) |
| 2369-2371 | `tests/cases`, ORDER BY and LIMIT/OFFSET on the db layer: 2369 multi-column ordering with ASC/DESC, the SQLite rowid tiebreak (not doubled when rowid is named), OFFSET with or without LIMIT in both dialects; 2370 ordering over a table of duplicate keys against SQLite, paging with LIMIT/OFFSET, offset alone, aliases, findOne; 2371 refusal of an order column that is not a real table column, selected alias, grouped column or aggregate alias (claimed for cases 2369-2371, all three used) |
| 2380-2383 | `tests/cases`, LEFT joins, ON filters and HAVING on the db layer: 2380 INNER/LEFT join and ON-filter compilation plus HAVING expansion of aggregate aliases to aggregate expressions in both dialects; 2381 LEFT JOIN against SQLite with SQL NULL projection for unmatched rows, ON-filter preservation, IS NULL/IS NOT NULL and COUNT(column) vs COUNT(*); 2382 HAVING over grouped rows against SQLite with grouped columns, aggregate aliases, combinators, NULL sums and paging; 2383 refusals for HAVING without groups, unknown having keys, bad join types and bad join filters (claimed for cases 2380-2383, all four used) |
| 2420-2423 | `tests/cases`, indexes and the planner on the db layer: 2420 single, composite and unique index DDL compile to upper-case SQL in both dialects; 2421 indexes stay maintained across insert, update and delete against SQLite, including unique refusal and index listing/drop; 2422 the engine planner uses single and composite indexes for equality, composite prefix and two-table join paths and returns to a scan after drop; 2423 index DDL refusals for names, column lists and drivers (claimed for cases 2420-2423, all four used) |
| 2424-2427 | `tests/cases`, planner layer on the db indexes: 2424 analyze writes row counts and distinct counts for indexed columns into db_stats and refreshes after writes; 2425 plan returns query-plan text naming the chosen index or a scan with its reason; 2426 auto-index creates an index for an unindexed equality predicate (and for a second composite column) and plans it; 2427 two-table join plan picks the base equality index, single join index and composite user_id/status index (claimed for cases 2424-2427, all four used) |
| 2580-2581 | `tests/cases`, the full web example `examples/web/notes`: 2580 the app over a live socket with a CSRF form post, db-layer list/detail, JSON API, static mount, delete and 404, and 2581 the 422/403 refusals, JSON 404s, oldest-first API order and delete behaviour (claimed for case 2580, cases 2580-2581 used) |
| 2582-2585 | `tests/cases`, the `std/web/middleware` chain: 2582 request logger entries with method, path, status and duration including 404 and a thrown 418; 2583 CORS allowlist headers, allowed and denied preflights and wildcard; 2584 body limit exact pass and JSON 413 before the route; 2585 before/after/chain order and the logger -> cors -> bodyLimit stack (claimed for case 2582, cases 2582-2585 used) |
| 2362-2364, 2368 | `tests/cases`, the db layer's grouping and join surface: 2362 GROUP BY and the four aggregate functions (`count`, `sum`, `min`, `max`) compile to upper-case SQL with bound parameters in both dialects, plus projection aliases; 2363 the same grouped queries against SQLite with real rows; 2364 the inner JOIN compiles to `INNER JOIN ... ON` with qualified references and runs against SQLite; 2368 every refusal outside the closed shape -- unknown aggregate, missing column, duplicate result name, bad join and qualified names (claimed for cases 2362-2364 and 2368, all four used) |
| 2372-2375, 2378, 2388-2389 | `tests/cases`, the web framework App layer `std/web/app`: 2372 routes, middleware and HTML/JSON error pages, 2373 the form, JSON and TOON body parsers with 415/400 refusals, 2374 sessions, CSRF wiring and cookie/redirect helpers, 2375 templates with layouts, views directory and the error view, 2378 `Router.resolve` match table, 2388 the layer over a live server end to end, 2389 static mounts (claimed for case 2372, cases 2372-2375, 2378, 2388-2389 used) |
| 2320-2322 | `tests/cases`, the Tandem-native `lib/db/db.tdm` table API: 2320 the pure compilers for both dialects emit upper-case SQL with quoted identifiers, bound placeholders and the filter shape (bare value, null, IN, all operators, `or`/`not`, order/limit/offset); 2321 the table handle over SQLite for create, createMany, find, findOne, update and remove; 2322 every refusal before the engine, from unknown operators and drivers to empty shapes and bad identifiers (claimed for cases 2320-2322, all three used) |
| 2355-2357 | `tests/cases`, SQLite durability through `bsqlite`: 2355 the durable WAL+`synchronous=FULL` open preset, explicit overrides, `journalMode()`/`synchronous()`/`checkpoint()`/`integrityCheck()` and every option refusal; 2356 a writer killed with `SIGKILL` inside an open batch transaction and reopened with a consistent WAL, `ok` integrity and no partial batch; 2357 the `db` table handle over a durable connection with rollback, persistence across reopen and a truncating checkpoint (claimed for cases 2355-2357, all three used) |
| 2403-2405 | `tests/cases`, SQLite WAL recovery in `lib/db/recovery.tdm`: 2403 a WAL with a spilled uncommitted transaction after three commits recovers every committed row, discards the uncommitted tail and reports the committed and uncommitted frame counts; 2404 a crash copy whose WAL is truncated eight bytes inside the final frame reports the tear, recovers the two earlier commits, drops the torn transaction and keeps integrity_check ok; 2405 a flipped page byte makes `recovery.open` throw WalError WAL_CORRUPT_FRAME naming frame 0 page and offset, a damaged header throws WAL_CORRUPT_HEADER, and a database with no WAL scans clean (claimed for cases 2403-2405, all three used) |
| 2400-2402 | `tests/cases`, the db snapshot/compaction helpers in `lib/db/snapshot.tdm`: 2400 a snapshot from a durable WAL connection includes committed rows, verifies with integrity_check, and stays frozen while the live connection writes and updates; 2401 compaction after deleting 1990 of 2000 1KB rows reports exact before/after bytes, shrinks the file, survives a second pass and reopens with the 10 rows; 2402 existing-destination no-overwrite, empty/missing paths, corrupt snapshot not ok, and :memory: compaction refusal (claimed for cases 2400-2402, all three used) |
| 2365-2367 | `tests/cases`, the db schema migration runner in `lib/db/migrate.tdm` against file databases: 2365 migrations passed out of order apply by version inside transactions, record in `schema_migrations`, skip on a second run and persist across reopen; 2366 rollback reverts only the last applied migration, walks back one step at a time, refuses no down and missing list versions, and answers null when empty; 2367 gap, start, duplicate, version, name and up/down refusals before touching the database, and a failing step leaving no schema, row or record behind (claimed for cases 2365-2367, all three used) |
| 2308-2308 | `tests/cases`, the growable text buffer `Builder` (runtime/builder.c): appends, the inline and doubling growth edges, the ASCII and code-point flags folded per append, `toString()` staying non-destructive while `take()` hands the text over and resets, `clear()`, `len()`, and the counted literal append loop agreeing with the call path (claimed for case 2308, case 2308 used) |
| 2306-2306 | `tests/cases`, `xs.filter(x => ...)` with the arrow written at the call site: the emitter builds the filter loop and calls the arrow's function directly, with the all-strings flag kept exactly when the receiver was all strings and something was kept, beside the captured, variable, index and throwing shapes (claimed for case 2306, case 2306 used) |
| 2162-2162 | `tests/cases`, the integral fast path in `concat_text_number` and the four values that fall through it to `format_double_len` -- a fractional number, NaN, an infinity and 2^53 and above -- with the result's ASCII flag decided from the text half and a key round-tripping through a Map (claimed for case 2162, case 2162 used) |
| 2163-2163 | `tests/cases`, the constant folder and the runtime agree on a number turned into text: an integral literal at 2^53 and above prints the shortest digits that read back as the same double, the same as `String(x)` and as the same number built at run time (claimed for case 2163, case 2163 used) |
| 2160-2169 | `tests/cases`, the clock the benchmark table is timed with: `os.hrtime()` reads `CLOCK_MONOTONIC` in a `[seconds, nanoseconds]` pair, and a millisecond figure taken from it carries the fractional part `Date.now()` could not give -- the two facts the twenty-two rows depend on, in 2160 (claimed for case 2160, case 2160 used) |
| 1820-1829 | `tests/cases`, a pattern over any iterable: an array pattern reads its source the way `for..of` does, so a Set, a string, a generator and a class declaring `iterate()` all destructure, and it pulls only the elements it names. 1820 the family with the reference's answers, 1821 laziness (a generator stops at the yield the pattern needed; a generator held in a variable resumes for a second pattern because this tree does not close an iterator, which the case states as a divergence, while a Set starts over), 1822 a nested pattern iterating its own element, 1823-1825 the refusals (a number, an array-like object, `null`), 1826 a source the checker cannot name (claimed for case 1820, cases 1820-1826 used) |
| 1810-1819 | `tests/cases`, the interface annotation at the door: a parameter of a method, an arrow or a constructor is checked at entry, where the checker had no call site to prove the argument with, and the door answered an interface by class membership alone — so a literal an annotated `fn` accepted was refused one frame in. 1810 the five positions answered in one program, 1811 what a shape may carry (a method member as a function field, an optional member absent and present, an undeclared member ignored, and a class that names the interface still passing nominally), 1812-1814 the refusals — a member missing, a member of the wrong type, and a method member that cannot be called — each through `any` so the sentence is the door's own (claimed for case 1810, cases 1810-1814 used); 1815-1819 are the pattern's slots: a pattern may name more slots than its source holds and a missing slot binds undefined -- every reference answer in one program in 1815, the same read in a parameter, nested, `any`-typed and string sources in 1816, the indexing read still bounds-checked in 1817, and the two refusals a rest element needs -- it must be last, and it cannot have a default -- in 1818-1819 |
| 1930-1969 | `tests/cases`, the image and canvas surface: 1930 every PNG colour type, bit depth, tRNS form, scanline filter and Adam7 pass decoded to the fixture generator's SHA-256, the five JPEG shapes and the EXIF orientation, the three GIFs, and a PNG round trip; 1931 the canvas — solid fill, linear and radial gradients, a rounded rectangle, an arc, a clip, `toImage` and the PNG encode agreeing, save/restore, and text where the box has fonts; 1932 the WebP refusal naming itself (claimed for case 1930, cases 1930-1932 used) |
| 1780-1789 | `tests/cases`, the `http` surface's validity predicates: `isValidHeaderName` and `isValidHeaderValue` answer where the `validate*` pair raises, and the case asserts the two spellings agree input by input (claimed for case 1780, case 1780 used) |
| 2200-2249 | `tests/cases`, the web stack: the HTTP/1.1 server under `std/net/http` (2200-2203), the OAuth client under `std/net/oauth` (2210-2214), sessions under `std/web/session` (2220-2224), assets under `std/web/assets` (2230-2234), the router and middleware under `std/web/router` (2240-2244), the WebSocket upgrade hook under `std/net/http` (2241-2243), request-body streaming with response gzip under `std/net/http` (2245-2248), and multi-range refusal under `std/web/assets` (2249) (claimed for case 2200, cases 2200-2203, 2210-2214, 2220-2224, 2230-2234, 2240, 2241-2243, 2245-2248 and 2249 used) |
| 2250-2259 | `tests/cases`, assets conditional and range follow-up and HTTP server and WebSocket hardening: 2250 the `cacheControl` override on file answers and 304s, 2251 revalidation precedence, Last-Modified, If-Range and exact 206 slice bytes, 2252 request-line/header caps as 431, 2253 fixed/chunked body caps as 413, 2254 idle keep-alive timeout, 2255 slow-header 408, 2256 graceful shutdown draining an in-flight response, 2257 ws.connect framing/fragmentation/ping-pong/close-code, 2258 server permessage-deflate negotiation and compressed frames, 2259 client permessage-deflate offer/send/receive (claimed for case 2250, cases 2250-2259 used) |
| 2270-2279 | `tests/cases`, multipart/form-data under `std/net/http`: 2270 a small form parse, byte-split parser and live server round trip, 2271 a binary file upload streamed to temp files, 2272 the body/part/header limits, 2273 malformed boundary and part refusals (claimed for case 2270, cases 2270-2273 used) |
| 2372-2375, 2378, 2388-2389 | `tests/cases`, the web framework App layer `std/web/app`: 2372 routes, middleware and HTML/JSON error pages, 2373 the form, JSON and TOON body parsers with 415/400 refusals, 2374 sessions, CSRF wiring and cookie/redirect helpers, 2375 templates with layouts, views directory and the error view, 2378 `Router.resolve` match table, 2388 the layer over a live server end to end, 2389 static mounts (claimed for case 2372, cases 2372-2375, 2378, 2388-2389 used) |
| 2280-2289 | `tests/cases`, the HTTP/1.1 client under `std/net/http`: 2280 keep-alive connection reuse and the idle pool cap, 2281 redirect method rules and hop limit, 2282 gzip request and decode, 2283 cookie store/send and deletion, 2284 per-request timeout, 2285 body limit and the no-TLS/no-HTTP/2 limits (claimed for case 2280, cases 2280-2285 used) |
| 2290-2299 | `tests/cases`, the `tandem web dev` server: 2290 HTML live-reload injection and an SSE reload on source edit, 2291 a failed build's error page and terminal message followed by recovery (claimed for case 2290, cases 2290-2291 used) |
| 2620-2639 | `tests/cases`, server-sent events under `std/net/http`: 2620 event order and parsed fields, 2621 reconnect resume with Last-Event-ID, 2622 resync and ping comments on the wire, 2623 writer backpressure with a slow reader (claimed for case 2620, cases 2620-2623 used) |
| 2260-2269 | `tests/cases`, the HTML template engine `std/web/template`: 2260 smoke render and compile-once caching, 2261 escaping by default and the raw escape, 2262 loops and conditionals over a Map or plain-object context, 2263 includes, layouts and chained blocks, 2264 malformed tags and every refusal with its location and fix, 2265 the filter pipeline (`upper`, `lower`, `length`, `default`, `date`) in interpolation, conditions and loops, 2266 the escape matrix across HTML text, attribute, URL-component and JavaScript-string positions through the helpers, `escapeIn` and the terminal filters, 2267 filter refusals: unknown and misplaced filters, wrong arguments and bad date formats (claimed for case 2260, cases 2260-2267 used) |
| 1800-1809 | `tests/cases`, the number-to-text writer's digit pairs and the two concatenation entries the emitter names: every power of ten on both sides of it in 1800, a built key round-tripping through a map in 1801, `String`, a template and an empty text half agreeing with `"k" + n` in 1802, and a character read at a boxed index on both of the arms the emitter chooses between in 1803, and every path of `Array#join` -- converted and nullish pieces, a separator, a non-ASCII separator, a result past the first capacity, pieces longer than a word and an empty array -- in 1804 (claimed for case 1800, cases 1800-1804 used) || 1800-1809 | `tests/cases`, the number-to-text writer's digit pairs and the two concatenation entries the emitter names: every power of ten on both sides of it in 1800, a built key round-tripping through a map in 1801, `String`, a template and an empty text half agreeing with `"k" + n` in 1802, and a character read at a boxed index on both of the arms the emitter chooses between in 1803, and every path of `Array#join` -- converted and nullish pieces, a separator, a non-ASCII separator, a result past the first capacity, pieces longer than a word and an empty array -- in 1804, and the paths that stop an array being all strings -- a push through an alias, a splice, an index assignment, a delete, a map of numbers -- in 1805 (claimed for case 1800, cases 1800-1805 used) |
| 1770-1779 | `tests/cases`, the `url` surface's file-URL pair: `pathToFileURL` escaping `%`, `?`, `#`, space, backslash and non-ASCII while the sub-delimiters stay literal, and `fileURLToPath` decoding them, taking `localhost` only, and refusing a foreign scheme, a foreign host and an encoded `/` (claimed for case 1770, cases 1770-1771 used) |
| 1750-1759 | `tests/cases`, the host `dns` surface's reference names: `getServers` reading the resolver's own file, `getDefaultResultOrder`/`setDefaultResultOrder` applied to the answers, and `lookupService` answering an address's names (claimed for case 1750, case 1750 used) |
| 1740-1749 | `tests/cases`, the host `fs` surface's reference names: `fchmodSync`/`futimesSync` on a descriptor, `lutimesSync` refused to follow a link (a symlink whose target keeps its own time), and `mkstemp`/`mkstempSync` answering `{ path, fd }` (claimed for case 1740, case 1740 used) |
| 1730-1739 | `tests/cases`, the host `zlib` surface's reference names: the four `*Sync` spellings of the calls the tree already had, `gzipSync`/`gunzipSync` over the same container, and `crc32`/`crc32c` against the published check values (claimed for case 1723, cases 1723-1724 used) |
| 1720-1729 | `tests/cases`, the host `crypto` surface's reference names: `pbkdf2Sync`, `hkdfSync`, `timingSafeEqual`, `randomUUID`, `getHashes`, `getFips`/`setFips`, each against the reference's own bytes (claimed for case 1720, cases 1720-1722 used) |
| 1710-1719 | `tests/cases`, the same protocol's checker: a class the checker can name and that declares no `iterate` is refused before it builds, while a union arm and an unnameable value keep the run-time sentence, and a subclass that inherits `iterate` is not refused (claimed for case 1710, cases 1710-1713 used) |
| 1500-1509 | `tests/cases`, the string replace family's function arm: `String#replace` in 1500 and `String#replaceAll` in 1501; then the lexer's token boundaries -- names and keywords in 1502, numbers in 1503, strings in 1504 and comments in 1505, with the rules written in `docs/lexer-boundaries.md`, plus the line the stray-close refusal must not cross in 1506, and one member of every routed family called through a runtime-typed `any` receiver in 1507 (claimed for case 1500, cases 1500-1507 used) |
| 1450-1479 | `tests/cases`, the AES-256-GCM audit: NIST CAVP known answers in 1450, a CAVP failure vector in 1452 and a key of the wrong length in 1453; then the `tui` surface — a diffed frame in 1454 and 1455, key records in 1456, a refused attribute in 1457, and the width rules: a wide column at four widths in 1458, a wide glyph with one column left in 1459, a strip that elides in 1460 and a wide label clipped to whole glyphs in 1461 (claimed for case 1450, cases 1450-1461 used) |
| 2440-2444 | `tests/cases`, the streaming JSON writer: the reader event stream written back to the compact reference in 2440, and grammar refusals, JSON Lines documents, depth ceiling and handle protocol in 2441 (claimed for case 2440, cases 2440-2441 used) |
| 1830-1929 | `tests/cases`, the formats and compression surface: zip's stored and deflated members in 1832, gzip's members and its level in 1833, and tar's three formats and its writer in 1834, then lz4, snappy, zstd, xz, csv, toml, md, cbor, msgpack, yaml and proto as each lands, the TOON codec's round trip and edge cases in 1844, the `crush` runtime codec's `.cr` archives in 1845, its stored/LZ chooser with the optimal parse and CLI stored blocks in 1846, multi-file archives — files, directories and symlinks with cross-file dedup and a CLI-written tree in 1847 — and the streaming extract to a directory in 1848, BWT blocks (kind 3) with kind-3 archives read and written in 1849, the streaming JSON reader's round trip, JSON Lines and refusals in 1850-1851, and the streaming writer in 1852 (cases 1832-1852 used), and the file-backed streaming reader (tree plus single archive, and its refusals) in 2460-2461, ranged reads — cross-block ranges, clamping and refusals, and reference-backed blocks — in 2462-2464 (claimed for cases 2460-2464, cases 1832-1852 and 2460-2464 used) |
| 1490-1499 | `tests/cases`, the OpenTUI rewrite: the flex layout engine's hand-computed rectangles, then the renderer and each widget (claimed for case 1490, cases 1490-1499 used) |
| 1510-1599 | `tests/cases`, the OpenTUI rewrite, allocated by the Captain: the text area and every widget and interaction case that follows it (claimed for case 1510) |
| 1830-1839 | `tests/cases`, the native `ui` library: the canvas, the bundled font and the X11 event decoder, all without a display (claimed for case 1830, case 1830 used) |
| 1280-1289 | `tests/cases`, the string emitter's inline character read (claimed for case 1280) |
| 1070-1079 | `tests/cases`, the Array/Object/String parity work (second block, taken when 1010-1019 filled) |
| 1080-1089 | `tests/cases`, the built-in lane's repair cases |
| 1091-1099 | `tests/cases`, the built-in lane's repair cases, second block (1080-1089 was taken by the host surface) |
| 1100-1119 | `tests/cases`, the host surface: net |
| 1200-1219 | `tests/cases`, the host surface: net (second block, taken when 1100-1119 filled) |
| 1220-1229 | `tests/cases`, string building and allocation |
| 2080-2149 | `tests/cases`, the database surface (lane jam_01MAJ01MS5KN4ER3A49FJEC6NT), granted 23 Dec: the exported type alias a shared interface is spelled with in 2080, then `lib/sql`'s interface in 2100 and the drivers behind it (claimed for case 2080, cases 2080, 2100, 2110, 2120, 2130 and 2140 used) |
| 900-919 | `tests/negative` |
| 961-989 | `tests/negative`, the lexer's boundary refusals and the sentences they print: a number and a name that do not fuse in 961, a trailing dot in 962, a fraction without a leading digit in 963, an exponent without digits in 964, a base prefix without digits in 965, an unterminated string in 966, a stray comment close in 967, a keyword used as a name in 968 and a separator outside the digits in 969; then what each refusal says -- the apostrophe string in 970, the unclosed block comment in 971, the two escape messages with the character they found in 972 and 973, the braced escape in 974, a numeric suffix in 975, a member read on a number in 976, two faults on one line in 977 and 978, a code point past the last one in 979, the unclosed template and pattern in 980 and 981, and half a surrogate pair in 982 (cases 961-982 used); the removed `this` keyword in 985 (the refusal names the keyword and what to write instead) |
| 986-987 | `tests/negative`, the module loader's bare-specifier refusals: a package that is not installed names the command that installs it, and a package whose manifest declares no `entry` says which key is missing (claimed for cases 986-987) |
| 992-995 | `tests/negative`, the numeric widths: 992 char refuses two code points rather than truncating, 993 `/` answers f64 so a whole half cannot narrow into i64, 994 an integer literal past 2^53 is refused at compile time, 995 a width annotation is a range (a u8 literal of 256 refused) (claimed for cases 992-995, all four used) |
| 920-947 | `tests/differential` |
| 958-998 | `tests/differential`, the built-in coverage against node and python |
| 1010-1049 | `tests/differential`, host builtins |
| 1027-1029 | `tests/differential`, the reference surface: node and Tandem agree on text, number spelling and the date forms (claimed for case 1027, 1027 used) |
| 940-959 | `tests/leaks` |
| 1181-1199 | `tests/cases`, the host-builtin surface (async forms, sqlite detail) |

A new suite takes the next free block above the ones in use and adds its row
here. Within a suite, take the next free number at the end; do not renumber.

**The blocks are a tie-break between crews working at once, nothing more.** They
do not change the rule above: within your suite you still take the next free
number at the end. What they stop is two threads each doing exactly that at the
same moment, both correct against `origin/main`, and colliding once both land —
which happened three times on 16 Dec (two `984`s, two `987`s nearly, and a `993`
claimed by a PR that was already open), and each time it was repaired by a third
thread while everyone else waited.

So: take the next number inside your block, in order, gaps notwithstanding. When
a block runs out, take the next unclaimed block above the highest allocated here
and add its row in the same pull request. Numbers below 1000 are history —
allocated before the blocks existed, not renumbered, and not to be reused.

## The documented case count

`tests/cases` holds one `.tdm` file per case, and nothing in the repository
stores how many there are. The tree is the count: `./tests/tooling.sh
--case-count` prints it, and `--check-case-count` checks the one claim the
documents do make about the suite's size.

That claim is a floor, not a total — the evidence bullet in MANIFESTO.md:

```
<!--case-count-floor-->400<!--/case-count-floor-->
```

`--check-case-count` fails when the tree holds fewer cases than the floor, when
the floor is missing or is not a number, and when a document states an exact
count again (`<!--case-count-->N<!--/case-count-->`). An exact count is now a
failure in itself, on any branch.

It used to be the opposite: an exact count in one place, rewritten by
`--write-case-count`, and every case-adding pull request had to bump it. That is
a number a person has to remember to change, and the merge defeats it — two pull
requests can each bump it correctly from their own base, and once both land main
holds both cases and states the older number. It went red four times in one
night that way, in a place no pull request could repair, twice from the same
merge window. A floor removes the number that was being bumped, so a
case-adding pull request now changes no document at all, and the check still
fails if the documents ever claim more cases than the tree holds.

## Host ids

`runtime/hostmethods.h` is the single list of host method ids and host tags, and
`tests/hostids.txt` is the manifest of every `(name, id)` pair it holds. The `ids`
tooling check compiles `tests/hostids.c` and compares `--print` against that file,
so **adding an id means appending its line to the manifest in the same commit**,
and changing an existing line means renumbering something another thread's code
may already depend on. Ids are first-come: take the next free number at the end of
your family's block and leave the rest alone.

The `family-merge` check exists for the other half of the same file. A namespace
PR appends a family, a feature PR appends a method, and in C both have to name
something in a shared list — so the check runs the merge (`git merge-file` on two
throwaway copies) and requires it clean, with a negative control proving that two
new families appending at the same tail still conflict. If a change makes that
first merge conflict, the check fails rather than the next pair of PRs.

## Directives

`tests/run.sh`:

    //! expect: <regex>    the program must fail and stderr must match
    //! stdout: <regex>    stdout must match
    //! env: NAME=value    extra environment ($ROOT expands to the repo root)
    //! timeout: <secs>    watchdog limit for this case, if it needs longer

Each case program runs in its own session under a watchdog, and is killed by
process group rather than by pid, so a case that hangs or forks cannot outlive
the run: a hang is `exit status 124` and a `FAIL` line, not a suite that never
finishes. `TANDEM_TEST_TIMEOUT` sets the limit (60 s by default), and a case
that is slow by design raises it for itself with `//! timeout:`. `TANDEM_TEST_JOBS`
sets the parallelism (8 by default), which drops to one, with a line saying so,
when `/tmp/capy-ci-active` exists because another project's CI is on the same
machine.

`TANDEM_TEST_TIMINGS=1` prints one `<case>,<milliseconds>` line per case after the
summary: the cost of compiling and running that case, as this run saw it, so a
caller can order the suite by duration with `sort -t, -k2 -n`. Nothing else in the
output matches `^[^ ]+,[0-9]+$`. With the variable unset the runner prints and
writes exactly what it printed and wrote before it existed, because other scripts
read this output.

`tests/negative.sh` adds the two directives that make a negative case mean
something:

    //! names: <text>     the matching diagnostic line must contain this
    //! line: <n>         the diagnostic must be reported at line n

and requires a positive twin, `<case>.ok.tdm`, which must compile and exit 0.

`tests/differential.sh` compares a case's stdout against `<case>.js` (node) or
`<case>.py` (python3); a disagreement has to be recorded in
`<case>.divergence`, in the format the runner documents at the top.

The committed cases pin the expressions someone thought to write down.
`tools/gen_differential_session.py --seed <n>` generates the ones nobody thought
of: a seeded program of date, number and string expressions, the same source
through both languages, and a byte-for-byte diff of the two stdouts. It prints
the seed, and the seed is the whole session, so a disagreement found at 03:00
re-runs identically at noon; each finding then becomes a case of its own. Every
Date defect this lane fixed came from one of these sessions.

`tests/leaks.sh` cases assert on `memory.stats()` themselves and need no
directive beyond an optional `//! stdout:`.

## Why negative cases are separate

`tests/run.sh` accepts *either* a build failure or a runtime failure for an
`//! expect:` case. That is the right rule for the functional suite, which cares
that the program does not produce wrong answers. It is the wrong rule for a
type-checker test: a check that moves from the analyzer into the interpreter
still fails the program, still prints a similar message, and still passes. The
negative suite asserts what the functional suite cannot — that the program never
compiles, that no binary is produced, that the message names the thing that is
wrong, and that the corrected program is accepted.

## The wasm groups

Two groups in `tests/tooling.sh` cover the wasm32-wasip1 build:

- `wasm-audit` needs nothing but the tree. Every `tandem_<name>_method` the
  host dispatch in `runtime/builtins.c` names must be defined by a file in
  `WASM_RUNTIME_SOURCES` (`compiler/build.c`) or by a stub in
  `runtime/wasm.c`. A host added to the native runtime without a wasm decision
  otherwise only fails a wasm link; this catches it in `tooling` instead.
- `wasm` compiles `tests/tooling/fixtures/wasm-toon.tdm` with `tandem wasm`,
  runs it through `playground/run-wasm.mjs` (the same WASI shim the page uses)
  and checks for `toon ok`; then compiles `wasm-no-fs.tdm` and checks the stub
  message names the missing filesystem; then compiles and runs
  `wasm-async.tdm` (a generator, `await delay(ms)` and `Promise.all`) through
  the shim's JSPI flow scheduler and checks for `async ok`; then compiles and
  runs `wasm-gc.tdm` (4000 strings in a loop) and checks that the collector
  ran, the live heap stayed under 2 MiB and linear memory under 8 MiB
  (`gc ok runs=... live=... wasm=...`); then compiles and runs
  `wasm-fetch.tdm` against the local HTTP server `run-wasm.mjs` starts and
  checks `fetch ok` for a GET, a POST and a catchable connection failure;
  `wasm-fetch-stream.tdm` reads a 128 KiB `/stream` body in chunks through
  `onChunk` and checks `stream ok chunks=8 total=131072`;
  `wasm-args.tdm` checks that extra `run-wasm.mjs` arguments reach `argv`
  (`args ok 12,two`). It needs
  `node` with JSPI and a wasi-sysroot (`TANDEM_WASI_SYSROOT`, or
  `~/.local/opt/wasi/wasi-sysroot-35.0+m`) and skips cleanly when either is
  absent.
| 2358-2360 | `tests/cases`, core-tier raw I/O: 2358 reads stdin and writes it to stdout byte by byte through readByte/writeByte, 2359 upper-cases ASCII on the same raw syscall path, and 2360 checks that readByte returns -1 at end of input (claimed for case 2358, cases 2358-2360 used) |
| 2500-2503 | `tests/cases`, the fused Map/Set text-and-number key path: 2500 checks insert and lookup over inline, heap, negative, fractional, large and non-ASCII keys and the stored key's flags; 2501 keeps a same-named user `has`/`set` method and a Set lookup working; 2502 falls back when a statically string expression is undefined at run time; 2503 proves repeated lookups retain the map size and a duplicate insert updates the value |
| 2504 | `tests/cases`, numeric Map/Set fast path: SameValueZero for 0/-0 and NaN, Set.add dedup, and a user class with its own numeric `has`/`add` methods |
| 2384-2393 | `tests/cases`, the production `tandem web build`: 2384 emits the compiled server plus content-hashed static files, rewrites HTML references, serves immutable cache headers and 404s from the built app, 2385 `--watch` rebuilds on a static-source edit and replaces the old hash, 2386 a compiler error exits 1 and writes no public output (claimed for case 2384, cases 2384-2386 used) |
| 2640-2640 | `tests/cases`, tui frame cost: 2640 pins that `tui.text` clips to the viewport before decoding (an off-screen row draws nothing, an edge-cut run keeps its visible cells, and 20x the off-screen lines does not cost 20x the time) (claimed for case 2640, case 2640 used) |
| 2600-2619 | `tests/cases`, production serving correctness in the `tandem web build` output: 2600 one fingerprinted CSS URL serves plain and precompressed gzip from the emitted `.gz` sibling, with a SHA-256 content-hash ETag and `If-None-Match` 304 for both, 2601 rewritten HTML gets the same gzip sibling, content-hash ETag and conditional 304, 2602 a fingerprinted PNG gets the content-hash ETag without a gzip sibling or compression (claimed for case 2600, cases 2600-2602 used) |
| 2641-2643 | `tests/cases`, the tui input widget: 2641 pins that `tui.inputKey` edits the value from real key events (insert at the caret, left/right/home/end, backspace, delete, ctrl-w and ctrl-arrows by the word, and `false` for the keys the field does not take), 2642 pins what a focused field draws (the placeholder, the mask in place of the value, the window that keeps the caret in the box, and the cursor's cell), and 2643 pins that a frame drawing the 10,000-line log and the focused field stays inside the 16 ms budget (claimed for case 2641, cases 2641-2643 used) |
| 2751-2769 | `tests/cases`, runtime-in-Tandem struct-level ports: 2751 the layout.h tagged-word helpers and buffer-backed Str/Arr layouts, 2752 the objects instance layout across a buffer against a class instance, 2760 the core allocator Chunk/Block/FreeBlock pointer headers and pointer arrays, 2761 the objects MethodEntry/Class/ObjMap/TMap pointer arrays (claimed for case 2751, cases 2751-2752 and 2760-2761 used) |
| 2770-2779 | `tests/cases`, own-backend optimization: 2770 i64 loop counters with a constant bound inside int32 narrow to i32 and keep their sums in both step directions and from a negative start (claimed for case 2770, case 2770 used) |
| 2762-2762 | `tests/cases`, own-backend leaf inlining: 2762 small leaf functions (branches with several returns, parameters, locals) are inlined at their call sites while a recursive function stays a call (claimed for case 2762, case 2762 used) |
| 2544-2547 | `tests/cases`, the flat numeric matrix idiom: 2544 the recognised row loop builds every zero row in one call and the matrix answers with its lengths, independent rows and boundary writes; 2545 a row that escapes the loop (returned, or kept and written after it) keeps the general path and answers the same; 2546 a row whose width depends on the outer counter is ragged and keeps the general path; 2547 a build loop with extra work, and a fill of one instead of zero, also keep the general path (claimed for case 2544, cases 2544-2547 used) |
