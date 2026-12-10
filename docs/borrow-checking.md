# Borrow checking for manual buffers

Status: **stages 1-3 implemented conservatively; stages 4-5 are a sketch.**
The affine pass (`OWN_LIVE`, `OWN_FREED`, `OWN_MOVED` plus per-owner borrow
counts in `compiler/analyze.c`) enforces temporary and block-scoped borrows.
Lifetimes are lexical, there is no NLL refinement, and borrows are not part of
function signatures.

## What exists today

- A manual buffer has one owner. Assignment, passing to a Tandem function and
  returning move it; re-assignment re-owns.
- `&expr` and `&mut expr` parse (`N_BORROW`) and evaluate to the same value.
  A borrow never moves.
- Shared borrows may coexist. An exclusive (`&mut`) borrow requires no other
  borrow. Reading an owner conflicts with an exclusive borrow; moving or
  freeing one conflicts with any borrow.
- The `memory` builtins borrow implicitly: `read`, `readString` and `size`
  shared, `write` and `writeString` exclusive; `free` is an owning operation.
- A temporary borrow ends with its statement. A borrow stored in a variable
  (`const b = &buf;`) lives to the end of the block. Block exits restore the
  borrows of the enclosing state; deferred statements run after them.
- Branches join per-variable states and take the union of borrows; loops are
  conservative; `defer` bodies are replayed at block exit.
- Because regions are lexical, a borrow that escapes its block in a variable
  declared outside it is not tracked afterwards. This is the known hole the
  remaining stages address:

  ```tandem
  const buf = memory.alloc(8);
  const alias = &buf;
  memory.free(buf);
  memory.read(alias, 0);   // dangling, not reported
  ```

## Goal

Add the two rules that make borrows safe, on top of the affine pass:

1. **No dangling borrow.** An owner cannot be freed or moved while any borrow
   of it may still be used, and a borrow cannot outlive its owner.
2. **No conflicting access.** Any number of shared borrows (`&`) may coexist;
   a mutable borrow (`&mut`) is exclusive with every other borrow and with the
   owner's own use.

The checker stays compile-time and conservative. The runtime checks
(`Use after free`, `Double free`, bounds) remain the backstop.

## Borrow kinds

- `&expr` - shared borrow. Read-only use of the buffer.
- `&mut expr` - mutable borrow (new syntax). Exclusive, allows writes.
- The owner itself counts as an access when it is read, moved or freed.

`memory.read(buf, ...)`/`memory.size(buf)`/`println(buf)` are already borrowing
builtins; the model should treat their buffer argument as an implicit shared
borrow for the duration of the call. `memory.write`/`writeString` take an
implicit mutable borrow. `memory.free` is an owning operation and conflicts
with every live borrow.

## Lifetime model

Use lexical regions first (an NLL-style liveness refinement can come later):

- A borrow created in an expression lives until the end of the enclosing
  statement by default ("temporary borrow").
- If a borrow is stored (`const b = &buf;`), it lives until the last use of `b`
  in its block, or simply until the end of the block in the conservative
  version.
- A borrow passed as a call argument must not outlive the call, unless the
  callee's signature says it is returned.

Regions are the blocks the existing ownership pass already walks. This is
deliberately coarse: it rejects some valid programs instead of accepting an
invalid one.

## Extending the ownership state

`OwnEntry` grows a borrow record instead of a single state:

```c
typedef struct {
    int sym;          // the owner
    int state;        // OWN_NONE / LIVE / FREED / MOVED
    int shared;       // live shared borrows
    bool mut;         // a live exclusive borrow
} OwnEntry;
```

- `N_BORROW` with `&`: require `state == OWN_LIVE`, increment `shared`. With
  `&mut`: require `state == OWN_LIVE && shared == 0 && !mut`, set `mut`.
- A borrow ends at its region end: decrement `shared` or clear `mut`.
- Reading, moving or freeing an owner requires `shared == 0 && !mut` (the
  owner's own access is exclusive).
- `OWN_FREED` / `OWN_MOVED` with a live borrow is an error at the point of the
  free/move.

Because `OwnState` is copied for branches and loops, borrows follow the same
join rule: a borrow is certain after a join only when every path has it.
Dropping it on disagreement is conservative for "still borrowed" and may miss
an error, never invent one. `own_join` currently keeps a state only when both
sides agree; borrow counts join with `min`, and `mut` with logical AND.

`defer` needs one extra rule: a deferred statement runs at block exit, after
the block's borrows end, so it is checked against the post-borrow state. A
`defer` that frees an owner that is still borrowed on some path is reported.

## Function boundaries

Without signatures a borrow cannot be checked across calls. Two options:

1. **Minimal**: `&x` as an argument is a temporary borrow of the call; the
   callee receives an untracked value (today's behaviour). The caller keeps
   ownership, so it may free after the call. This is sound only if the callee
   does not keep the value - a documented contract, not a proof.
2. **Typed borrows**: allow `&` in parameter types, e.g.
   `fn fill(buf: &any, n: number)`, and in returns. The callee's parameter is
   marked borrowed, a move/free of it is rejected, and a returned borrow makes
   the caller's borrow live past the call. This needs a small type-annotation
   extension and a per-function summary of what it does with each parameter
   (borrows, moves, frees, returns).

Option 2 is the design worth building; option 1 is what the current syntax
does.

## Diagnostics

- `Use while borrowed: 'buf' is still borrowed`
- `Cannot move 'buf': it is borrowed`
- `Cannot free 'buf': it is borrowed`
- `Borrow of moved value: 'buf' has already been moved`
- `Borrow of freed value: 'buf' has already been freed`
- `Cannot borrow 'buf' mutably: it is already borrowed`

All reuse the `file:line:col:` prefix and the existing `compile_error` path.

## Staged plan

1. **Done.** Track temporary borrows within one full expression: `&buf` in a
   call excludes the implicit move and conflicts with another argument that
   moves or frees the same owner.
2. **Done, lexical version.** Borrows stored in variables get a block lifetime;
   "no free/move while borrowed" uses the existing join/loop conservatism.
3. **Done.** `&mut`, exclusivity, and implicit borrows for the `memory`
   builtins.
4. Add `&` to parameter/return types and a per-function parameter summary.
5. Only then consider NLL-style liveness to reduce false positives.

Each stage needs positive and negative `.tdm` cases, and the README/MANIFESTO
sections updated.

## Trade-offs

- **Lexical vs NLL**: lexical regions are simple and fit `own_stmt`; they reject
  valid code such as a borrow whose last use is before a later free. NLL needs
  a liveness pass over the same tree but no new runtime support.
- **Signature-less vs typed borrows**: without typed borrows the checker can
  never prove what a callee does with a borrow, so it either stays silent or
  relies on a contract.
- **No runtime counterpart**: ownership and borrowing are compile-time ideas;
  the value at run time is an ordinary pointer. Actual frees are still checked,
  which catches the memory-safety consequences even when the borrow checker is
  conservative.
- **Migration**: aliasing code that is valid today (`const b = buf;`) becomes a
  move under the affine rules; a borrow form (`const b = &buf;`) is the escape.
