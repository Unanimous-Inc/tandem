#!/usr/bin/env bash
# Tooling tests: the commands that are not "compile a program".
#
#   ./tests/tooling.sh            every check
#   ./tests/tooling.sh fmt        only the groups whose name contains "fmt";
#                                 a name that matches no group is an error
#
#   ./tests/tooling.sh --case-count         print how many cases the tree holds
#   ./tests/tooling.sh --check-case-count   check the documents' claim about it
#
# Unlike tests/cases, these are shell-driven assertions on the tool commands
# themselves: `tandem fmt`, `tandem lint`, `tandem check`, `tandem repl` and
# `tandem pkg`. A group is skipped when its command does not exist yet, so the
# file grows one group per feature.
#
# Set TOOLING_FULL=1 to add the slow corpus checks (they compile the whole
# test suite twice); CI leaves those out.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "tests: build the compiler first (make)" >&2
    exit 2
fi

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT

pass=0
fail=0
skip=0

filter=${1:-}

ok() {
    pass=$((pass + 1))
    printf 'ok    %s\n' "$1"
}

bad() {
    fail=$((fail + 1))
    printf 'FAIL  %s\n        %s\n' "$1" "$2"
}

skip_group() {
    skip=$((skip + 1))
    printf 'skip  %s (%s)\n' "$1" "$2"
}

wanted() {
    case "$1" in
        *"$filter"*) return 0 ;;
        *) return 1 ;;
    esac
}

# The group names, read from this file so the list cannot go stale: every group
# is an `if wanted NAME; then` block below.
known_groups() {
    sed -n 's/^if wanted \([a-z0-9-]*\); then$/\1/p' "$0" | sort -u
}

# A filter that matches no group would run no checks, and the tally would say
# "0/0 passed", which reads exactly like a pass. Someone will eventually believe
# a gate ran because of it, so an unrecognised name fails here, before anything
# runs, and prints no tally at all.
case "$filter" in
    "" | --case-count | --check-case-count)
        # No filter, or one of the two count flags: answered further down, after
        # the helpers that count the tree exist.
        ;;
    *)
        if ! known_groups | grep -qF -- "$filter"; then
            printf 'tests/tooling.sh: no check group matches "%s"\n' "$filter" >&2
            printf 'known groups: %s\n' "$(known_groups | tr '\n' ' ' | sed 's/ $//')" >&2
            printf 'run ./tests/tooling.sh with no argument for every check\n' >&2
            exit 2
        fi
        ;;
esac

# ---------------------------------------------------------------- case count
#
# The suite's size is a fact about the tree, not a number anyone maintains: every
# `.tdm` file under tests/cases is a case, and `--case-count` prints how many
# there are. The documents therefore store no exact count.
#
# They used to. A marker in MANIFESTO.md held it, and every case-adding PR had to
# bump that marker. That is a number a person has to remember to change, and two
# PRs that each bumped it correctly from their own base produce a main that holds
# both cases and states the older number: main went red four times in one night,
# in a place no pull request could repair, once twice in the same merge window.
#
# What the documents carry instead is a claim a case-adding PR never touches and
# a removal can break, in exactly one place:
#
#     <!--case-count-floor-->400<!--/case-count-floor-->
#
# The check compares that claim against the tree and fails when the tree holds
# fewer cases than the documents say it does. Stating an exact count again is
# itself a failure: the shape that let a stored number drift is gone, and putting
# one back is caught on the branch rather than on main afterwards.

# The number of case files in the tree.
case_count() {
    ( cd "$root" && ls tests/cases/*.tdm 2>/dev/null | wc -l | tr -d ' ' )
}

# How many floor markers the documents are expected to hold. One: the evidence
# bullet in MANIFESTO.md. A marker that disappears takes its check with it, so
# the number of places is asserted rather than assumed.
case_count_floor_markers_expected() { echo 1; }

# case_count_marker_places TAG: one "doc:line:value" per marker of that name, in
# file order. A line may hold more than one marker; either way the value is what
# sits between the two comment markers and nothing else.
case_count_marker_places() {
    local tag=$1 doc opening="<!--"$1"-->" closing="<!--/"$1"-->"
    for doc in README.md MANIFESTO.md; do
        [ -f "$root/$doc" ] || continue
        awk -v doc="$doc" -v opening="$opening" -v closing="$closing" '
            {
                line = $0
                while ((i = index(line, opening)) > 0) {
                    rest = substr(line, i + length(opening))
                    j = index(rest, closing)
                    if (j == 0) break
                    printf "%s:%d:%s\n", doc, NR, substr(rest, 1, j - 1)
                    line = substr(rest, j + length(closing))
                }
            }' "$root/$doc"
    done
}

# case_count_floor_places: the documented floor, with the line it is stated on.
case_count_floor_places() { case_count_marker_places case-count-floor; }

# case_count_exact_places: any exact-count marker left in the documents. These
# must not exist: see the note above. A document that still holds one is stating
# a number the tree can drift from.
case_count_exact_places() { case_count_marker_places case-count; }

case "$(basename "$0") $*" in
    *" --case-count"*)
        printf 'case-count: tests/cases holds %s files\n' "$(case_count)"
        exit 0
        ;;
    *" --check-case-count"*)
        cases=$(case_count)
        exact=$(case_count_exact_places)
        places=$(case_count_floor_places)
        found=$(printf '%s' "$places" | grep -c . || true)
        if [ -n "$exact" ]; then
            printf 'case-count: an exact count is stored again:\n%s\n' "$exact"
            printf 'the count is derived from the tree; state a floor instead (see tests/README.md)\n'
            exit 1
        fi
        if [ "$found" != "$(case_count_floor_markers_expected)" ]; then
            printf 'case-count: the documents state the suite size in %s places, expected %s\n' \
                "$found" "$(case_count_floor_markers_expected)"
            exit 1
        fi
        IFS=: read -r doc line claimed <<<"$places"
        case "$claimed" in
            '' | *[!0-9]*)
                printf 'case-count: %s:%s states no number (%s)\n' "$doc" "$line" "$claimed"
                exit 1
                ;;
        esac
        if [ "$cases" -lt "$claimed" ]; then
            printf 'case-count: tests/cases holds %s files, fewer than the %s %s:%s claims\n' \
                "$cases" "$claimed" "$doc" "$line"
            exit 1
        fi
        printf 'case-count: %s cases in tests/cases, documented floor %s at %s:%s\n' \
            "$cases" "$claimed" "$doc" "$line"
        exit 0
        ;;
esac

# has_command NAME: does this build have the subcommand?
has_command() {
    "$tandem" "$1" --help >/dev/null 2>&1
}

# ---------------------------------------------------------------- formatter

if wanted fmt; then
    if ! has_command fmt; then
        skip_group fmt "no fmt command"
    else
        # A file already in canonical form is left alone and check is quiet.
        mkdir -p "$work/clean"
        cat >"$work/clean/a.tdm" <<'TDM'
// Adds two numbers.
fn add(a: f64, b: f64): f64 {
  return a + b;
}

const x = add(1, 2);
println(x);
TDM
        if "$tandem" fmt --check "$work/clean/a.tdm" 2>"$work/clean.err"; then
            if [ -s "$work/clean.err" ]; then
                bad fmt-clean "check wrote to stderr on a clean file"
            else
                ok fmt-clean
            fi
        else
            bad fmt-clean "check failed on a canonical file: $(tr '\n' ' ' <"$work/clean.err")"
        fi

        # A misformatted file is reported, not rewritten, and the exit status
        # is non-zero.
        mkdir -p "$work/dirty"
        printf 'fn f( a:f64,b:f64 ):f64{return a+b;}\n' >"$work/dirty/a.tdm"
        cp "$work/dirty/a.tdm" "$work/dirty/before.tdm"
        if "$tandem" fmt --check "$work/dirty" >"$work/dirty.out" 2>"$work/dirty.err"; then
            bad fmt-check-exit "check exited 0 on a misformatted file"
        elif ! cmp -s "$work/dirty/a.tdm" "$work/dirty/before.tdm"; then
            bad fmt-check-writes "check rewrote the file"
        elif ! grep -q "not formatted" "$work/dirty.err"; then
            bad fmt-check-message "no 'not formatted' message: $(tr '\n' ' ' <"$work/dirty.err")"
        else
            ok fmt-check
        fi

        # The same file, formatted for real, comes out canonically.
        "$tandem" fmt "$work/dirty/a.tdm" 2>"$work/fmt.err"
        cat >"$work/dirty/want.tdm" <<'TDM'
fn f(a: f64, b: f64): f64 {
  return a + b;
}
TDM
        if cmp -s "$work/dirty/a.tdm" "$work/dirty/want.tdm"; then
            ok fmt-writes
        else
            bad fmt-writes "got: $(tr '\n' '|' <"$work/dirty/a.tdm")"
        fi
        if "$tandem" fmt --check "$work/dirty/a.tdm" 2>/dev/null; then
            ok fmt-fixed-point
        else
            bad fmt-fixed-point "the formatted file is not canonical"
        fi

        # Comments of both kinds survive, where they were, and a trailing
        # comment stays on its line.
        cat >"$work/c.tdm" <<'TDM'
// leading
const a = 1; // trailing
/* block */
const b = 2;
fn g(): f64 {
  // inner
  return a + b;
}
TDM
        cp "$work/c.tdm" "$work/c.orig.tdm"
        "$tandem" fmt "$work/c.tdm" 2>/dev/null
        if cmp -s "$work/c.tdm" "$work/c.orig.tdm"; then
            ok fmt-comments
        else
            bad fmt-comments "changed: $(diff -u "$work/c.orig.tdm" "$work/c.tdm" | head -n 20 | tr '\n' '|')"
        fi

        # A keyword that is also a member name keeps its argument list hugging:
        # `Array.of(1, 2)` is a call, while `for (const x of xs)` is a keyword.
        cat >"$work/kw.tdm" <<'TDM'
const xs = Array.of(1, 2);
for (const x of xs) {
  println(x);
}
TDM
        cp "$work/kw.tdm" "$work/kw.orig.tdm"
        "$tandem" fmt "$work/kw.tdm" 2>/dev/null
        if cmp -s "$work/kw.tdm" "$work/kw.orig.tdm"; then
            ok fmt-member-keyword
        else
            bad fmt-member-keyword "changed: $(diff -u "$work/kw.orig.tdm" "$work/kw.tdm" | head -n 20 | tr '\n' '|')"
        fi

        # A comment above a statement is not part of the call below it. Counting
        # it as part of the callee made every call under a comment break.
        cat >"$work/cm.tdm" <<'TDM'
// The comment above this statement is longer than the line under it, and the
// measurement used to include it.
assert(f("a") === 1);
TDM
        cp "$work/cm.tdm" "$work/cm.orig.tdm"
        "$tandem" fmt "$work/cm.tdm" 2>/dev/null
        if cmp -s "$work/cm.tdm" "$work/cm.orig.tdm"; then
            ok fmt-call-under-comment
        else
            bad fmt-call-under-comment "changed: $(diff -u "$work/cm.orig.tdm" "$work/cm.tdm" | head -n 20 | tr '\n' '|')"
        fi

        # Literals are copied from the source: escapes keep their spelling,
        # and a regular expression or template is untouched.
        cat >"$work/lit.tdm" <<'TDM'
const s = "\x41\t\u00e9";
const r = /a\/b[0-9]+/gi;
const t = `x ${1 + 1} y`;
const n = 0xFF;
println(s);
println(r.source);
println(t);
TDM
        cp "$work/lit.tdm" "$work/lit.orig.tdm"
        "$tandem" fmt "$work/lit.tdm" 2>/dev/null
        if cmp -s "$work/lit.tdm" "$work/lit.orig.tdm"; then
            ok fmt-literals
        else
            bad fmt-literals "changed: $(diff -u "$work/lit.orig.tdm" "$work/lit.tdm" | head -n 20 | tr '\n' '|')"
        fi

        # A literal that fits the 100-column budget stays on one line; one that
        # does not is printed one element per line, closer on its own line.
        # The budget is measured at the literal's own indentation.
        s95=$(printf 'x%.0s' $(seq 1 95))
        s97=$(printf 'x%.0s' $(seq 1 97))
        printf 'const fits = ["%s"];\nconst wraps = ["%s"];\n' "$s95" "$s97" >"$work/budget.tdm"
        "$tandem" fmt "$work/budget.tdm" 2>/dev/null
        if grep -q '^const fits = \["' "$work/budget.tdm" &&
            grep -q '^const wraps = \[$' "$work/budget.tdm"; then
            ok fmt-width-budget
        else
            bad fmt-width-budget "99 columns should stay inline and 101 should wrap: $(head -c 60 "$work/budget.tdm")"
        fi

        # A nested literal is decided at its own indent: the parent breaks and
        # the children stay inline.
        cat >"$work/nested.tdm" <<'TDM'
const rows = [{ id: 1, name: "alpha" }, { id: 2, name: "beta" }, { id: 3, name: "gamma" }, { id: 4, name: "delta" }];
TDM
        "$tandem" fmt "$work/nested.tdm" 2>/dev/null
        if grep -q "^const rows = \[$" "$work/nested.tdm" &&
            grep -q '^  { id: 1, name: "alpha" },$' "$work/nested.tdm" &&
            grep -q '^\];$' "$work/nested.tdm"; then
            ok fmt-width-nested
        else
            bad fmt-width-nested "got: $(tr '\n' '|' <"$work/nested.tdm")"
        fi

        # An empty literal is always inline, a trailing comma never survives,
        # and an element longer than the budget is never broken inside.
        long=$(printf 'y%.0s' $(seq 1 140))
        cat >"$work/edges.tdm" <<TDM
const emptyA = [];
const emptyB = {};
const trailing = [1, 2, 3,];
const trailingObj = { a: 1, b: 2, };
const single = ["$long"];
TDM
        "$tandem" fmt "$work/edges.tdm" 2>/dev/null
        if grep -q '^const emptyA = \[\];$' "$work/edges.tdm" &&
            grep -q '^const emptyB = {};$' "$work/edges.tdm" &&
            grep -q '^const trailing = \[1, 2, 3\];$' "$work/edges.tdm" &&
            grep -q '^const trailingObj = { a: 1, b: 2 };$' "$work/edges.tdm" &&
            grep -q "^  \"$long\"$" "$work/edges.tdm"; then
            ok fmt-width-edges
        else
            bad fmt-width-edges "got: $(tr '\n' '|' <"$work/edges.tdm")"
        fi

        # A comment inside a literal cannot be inline, so the literal breaks and
        # the comment keeps its own line. This is the one rule decided by
        # something other than width.
        cat >"$work/inlinecomment.tdm" <<'TDM'
const xs = [1, 2, // note
3];
TDM
        "$tandem" fmt "$work/inlinecomment.tdm" 2>/dev/null
        if grep -q '^const xs = \[$' "$work/inlinecomment.tdm" &&
            grep -q '^  2, // note$' "$work/inlinecomment.tdm" &&
            grep -q '^\];$' "$work/inlinecomment.tdm"; then
            ok fmt-width-comment
        else
            bad fmt-width-comment "got: $(tr '\n' '|' <"$work/inlinecomment.tdm")"
        fi

        # Formatting an over-budget literal twice changes nothing the second
        # time, and the whole width fixture set is a fixed point.
        cp "$work/budget.tdm" "$work/budget.once.tdm"
        "$tandem" fmt "$work/budget.tdm" 2>/dev/null
        if cmp -s "$work/budget.tdm" "$work/budget.once.tdm"; then
            ok fmt-width-idempotent
        else
            bad fmt-width-idempotent "a second run changed the layout"
        fi

        # A call's argument list and a function's parameter list follow the
        # same budget, and the callee counts towards the width.
        cat >"$work/calls.tdm" <<'TDM'
const small = short(1, 2);
const wide = nbodyStep(solarSystem(), 0.01, 100, true, "label", 42, 3.5, false, "another", 7, 8, 9);
const nested = outer(inner(1, 2), inner(3, 4), inner(5, 6), inner(7, 8), inner(9, 10), inner(11, 12), inner(13, 14), 15);
fn many(alpha: f64, beta: f64, gamma: f64, delta: f64, epsilon: f64, zeta: f64, eta: f64, theta: f64, iota: f64): void {
  println(alpha);
}
TDM
        "$tandem" fmt "$work/calls.tdm" 2>/dev/null
        if grep -q '^const small = short(1, 2);$' "$work/calls.tdm" &&
            grep -q '^const wide = nbodyStep(solarSystem(), 0.01, 100, true, "label", 42, 3.5, false, "another", 7, 8, 9);$' "$work/calls.tdm" &&
            grep -q '^const nested = outer($' "$work/calls.tdm" &&
            grep -q '^  inner(1, 2),$' "$work/calls.tdm" &&
            grep -q '^);$' "$work/calls.tdm" &&
            grep -q '^fn many($' "$work/calls.tdm" &&
            grep -q '^  alpha: f64,$' "$work/calls.tdm" &&
            grep -q '^): void {$' "$work/calls.tdm"; then
            ok fmt-width-calls
        else
            bad fmt-width-calls "got: $(tr '\n' '|' <"$work/calls.tdm")"
        fi

        # Out of scope on purpose: a control-flow head is never wrapped, and a
        # test asserts it rather than leaving the limit implied.
        printf 'if (alpha === beta && gamma !== delta && epsilon === zeta) {\n  println("x");\n}\n' >"$work/control.tdm"
        "$tandem" fmt "$work/control.tdm" 2>/dev/null
        if grep -q '^if (alpha === beta && gamma !== delta && epsilon === zeta) {$' "$work/control.tdm"; then
            ok fmt-width-control-head
        else
            bad fmt-width-control-head "got: $(tr '\n' '|' <"$work/control.tdm")"
        fi

        # A type that ends in `[]` is a type, not an indexing expression, so
        # the brace after it opens the body. The object-literal return type, the
        # `{}`-typed parameter and the arrow's object return are the siblings
        # that already worked; they are here so a change in the brace rule has
        # to keep them working.
        cat >"$work/retarr.tdm" <<'TDM'
fn f(): f64[] { return [1]; }
fn g(): f64[][] {
  return [[1]];
}
fn h(x: f64): string[] {
  return [String(x)];
}
fn p(): Point { return { x: 1, y: 2 }; }
fn q(box: { x: f64 }): f64 { return box.x; }
const arrow = (): { n: f64 } => ({ n: 1 });
TDM
        "$tandem" fmt "$work/retarr.tdm" 2>/dev/null
        cat >"$work/retarr.want.tdm" <<'TDM'
fn f(): f64[] {
  return [1];
}
fn g(): f64[][] {
  return [[1]];
}
fn h(x: f64): string[] {
  return [String(x)];
}
fn p(): Point {
  return { x: 1, y: 2 };
}
fn q(box: { x: f64 }): f64 {
  return box.x;
}
const arrow = (): { n: f64 } => ({ n: 1 });
TDM
        if cmp -s "$work/retarr.tdm" "$work/retarr.want.tdm"; then
            ok fmt-array-return-type
        else
            bad fmt-array-return-type "got: $(tr '\n' '|' <"$work/retarr.tdm")"
        fi

        # A constrained type parameter is three words in a row inside `<...>`,
        # and every word in a type-argument list hugs its predecessor. That is
        # right for `Box<f64>` and wrong for `T extends f64`: hugging both
        # produced `Textendsnumber`, which no longer parses. A whole-tree pass
        # of that shape left two demos that could not compile, and the fixed
        # point could not see it, because the broken text was its own output.
        # The format is asserted *and* the result is fed back to the compiler:
        # text that is canonically formatted and does not parse is the failure
        # that got through, so the bytes alone are not enough.
        cat >"$work/generic.tdm" <<'TDM'
fn clamp<T extends f64>(value: T, lo: T, hi: T): T {
  return value;
}

println(String(clamp(5, 1, 10)));
TDM
        "$tandem" fmt "$work/generic.tdm" 2>/dev/null
        if grep -q '^fn clamp<T extends f64>(value: T, lo: T, hi: T): T {$' "$work/generic.tdm" &&
            grep -q '^  return value;$' "$work/generic.tdm" &&
            "$tandem" check "$work/generic.tdm" >/dev/null 2>&1; then
            ok fmt-generic-constraint
        else
            bad fmt-generic-constraint "got: $(tr '\n' '|' <"$work/generic.tdm")"
        fi

        # A file that does not tokenise is not a Tandem source, so it is named
        # and skipped rather than counted as badly formatted -- but it is never
        # written to. `--strict` is the caller that insists every file parses.
        printf 'const s = "unterminated;\n' >"$work/broken.tdm"
        cp "$work/broken.tdm" "$work/broken.orig.tdm"
        if ! "$tandem" fmt "$work/broken.tdm" 2>"$work/broken.err"; then
            bad fmt-skips-broken "exited non-zero on a file that does not lex"
        elif ! cmp -s "$work/broken.tdm" "$work/broken.orig.tdm"; then
            bad fmt-skips-broken "wrote to a file that does not lex"
        elif ! grep -q "skipped: not a Tandem source" "$work/broken.err"; then
            bad fmt-skips-broken "no skip message: $(tr '\n' ' ' <"$work/broken.err")"
        else
            ok fmt-skips-broken
        fi
        if "$tandem" fmt --strict "$work/broken.tdm" 2>"$work/strict.err"; then
            bad fmt-strict-refuses "--strict exited 0 on a file that does not lex"
        elif ! cmp -s "$work/broken.tdm" "$work/broken.orig.tdm"; then
            bad fmt-strict-refuses "wrote to a file that does not lex"
        else
            ok fmt-strict-refuses
        fi

        # `package.tdm` is a package manifest, not a source: never formatted,
        # never reported, and left byte for byte as it was.
        mkdir -p "$work/manifest"
        cat >"$work/manifest/package.tdm" <<'MANIFEST'
# A package manifest, key/value rather than Tandem.
name  = "geometry"
entry = "main.tdm"
MANIFEST
        cp "$work/clean/a.tdm" "$work/manifest/a.tdm"
        cp "$work/manifest/package.tdm" "$work/manifest.before.tdm"
        if ! "$tandem" fmt --check "$work/manifest" 2>"$work/manifest.err"; then
            bad fmt-skips-manifest "check failed on a tree whose only manifest is a package.tdm: $(tr '\n' ' ' <"$work/manifest.err")"
        elif [ -s "$work/manifest.err" ]; then
            bad fmt-skips-manifest "check reported the manifest: $(tr '\n' ' ' <"$work/manifest.err")"
        else
            "$tandem" fmt "$work/manifest" >/dev/null 2>&1
            if cmp -s "$work/manifest/package.tdm" "$work/manifest.before.tdm"; then
                ok fmt-skips-manifest
            else
                bad fmt-skips-manifest "rewrote the package manifest"
            fi
        fi

        # Formatting is a fixed point over the whole corpus. The three cases
        # that are deliberately unlexable are expected to fail and skipped.
        if [ -d "$root/tests/cases" ]; then
            mkdir -p "$work/corpus1"
            for f in "$root"/tests/cases/*.tdm; do
                cp "$f" "$work/corpus1/"
            done
            cp -r "$root/tests/cases/lib" "$work/corpus1/lib"
            "$tandem" fmt "$work/corpus1" >/dev/null 2>"$work/corpus.err"
            cp -r "$work/corpus1" "$work/corpus2"
            "$tandem" fmt "$work/corpus2" >/dev/null 2>&1
            if diff -r "$work/corpus1" "$work/corpus2" >"$work/corpus.diff" 2>&1; then
                ok fmt-corpus-fixed-point
            else
                bad fmt-corpus-fixed-point "$(head -n 5 "$work/corpus.diff" | tr '\n' '|')"
            fi
            # A sample of formatted cases still compiles and prints what the
            # original printed.
            sample="001-arithmetic-and-precedence 058-classes 225-for-in-keys 221-circular-format"
            for name in $sample; do
                if [ ! -f "$work/corpus1/$name.tdm" ]; then continue; fi
                "$tandem" build "$work/corpus1/$name.tdm" -o "$work/new.bin" -O1 \
                    >/dev/null 2>&1 || {
                    bad "fmt-runs-$name" "the formatted case no longer compiles"
                    continue
                }
                "$tandem" build "$root/tests/cases/$name.tdm" -o "$work/old.bin" -O1 \
                    >/dev/null 2>&1 || {
                    bad "fmt-runs-$name" "the original case no longer compiles"
                    continue
                }
                ( cd "$root" && "$work/old.bin" >"$work/old.out" 2>&1 )
                ( cd "$root" && "$work/new.bin" >"$work/new.out" 2>&1 )
                if cmp -s "$work/old.out" "$work/new.out"; then
                    ok "fmt-runs-$name"
                else
                    bad "fmt-runs-$name" "output changed: $(diff "$work/old.out" "$work/new.out" | head -n 4 | tr '\n' '|')"
                fi
            done
        fi
    fi
fi


# ----------------------------------------------------------- formatted tree

# The group above proves the rules on scratch files. This one proves the tree the
# compiler ships with is the formatter's own output, so a hand-wrapped edit
# cannot land in a reviewed checkout. It is separate so `--check` on the corpus
# can be read (and skipped) on its own.
if wanted fmt-tree; then
    if [ ! -x "$tandem" ]; then
        bad fmt-tree "build first (make)"
    elif ! has_command fmt; then
        bad fmt-tree "this build has no fmt command"
    elif ! count=$(cd "$root" && find examples demos benchmarks -name '*.tdm' 2>/dev/null | wc -l); [ "$count" -eq 0 ]; then
        bad fmt-tree "found no .tdm files under examples demos benchmarks"
    else
        if out=$(cd "$root" && "$tandem" fmt --check examples demos benchmarks 2>&1); then
            ok "fmt-tree ($count files canonical)"
        else
            n=$(printf '%s\n' "$out" | grep -c 'not formatted')
            listed=$(printf '%s\n' "$out" | grep 'not formatted' | head -n 10 | tr '\n' ' ')
            more=""
            [ "$n" -gt 10 ] && more=" and $((n - 10)) more"
            bad fmt-tree "$n files not canonical (run: bin/tandem fmt examples demos benchmarks): $listed$more"
        fi
    fi
fi


# ------------------------------------------------------------- diagnostics

if wanted check; then
    if ! has_command check; then
        skip_group check "no check command"
    else
        # A clean file: no output, status 0, and nothing written.
        mkdir -p "$work/chk"
        cat >"$work/chk/ok.tdm" <<'TDM'
fn add(a: f64, b: f64): f64 {
  return a + b;
}
const total = add(2, 3);
assert(total === 5);
TDM
        ( cd "$work/chk" && "$tandem" check ok.tdm >out.txt 2>err.txt )
        chk_status=$?
        if [ "$chk_status" != 0 ]; then
            bad check-clean "exit $chk_status: $(tr '\n' ' ' <"$work/chk/err.txt")"
        elif [ -s "$work/chk/err.txt" ] || [ -s "$work/chk/out.txt" ]; then
            bad check-clean "check is not quiet on a clean file"
        elif [ -e "$work/chk/ok" ] || [ -e "$work/chk/a.out" ]; then
            bad check-clean "check wrote a binary"
        else
            ok check-clean
        fi

        # A type error: status 1 and the same message a build gives.
        cp "$root/tests/cases/016-let-with-the-wrong-type.tdm" "$work/chk/bad.tdm"
        "$tandem" check "$work/chk/bad.tdm" >/dev/null 2>"$work/chk/check.err"
        chk_status=$?
        "$tandem" build "$work/chk/bad.tdm" -o "$work/chk/bad" >/dev/null 2>"$work/chk/build.err"
        if [ "$chk_status" != 1 ]; then
            bad check-exit "exit $chk_status on a type error"
        elif ! cmp -s "$work/chk/check.err" "$work/chk/build.err"; then
            bad check-message "message differs from build: $(tr '\n' ' ' <"$work/chk/check.err")"
        else
            ok check-reports
        fi

        # check stops before the backend: it succeeds with an unusable
        # compiler, which a build cannot do.
        if TANDEM_CC=/bin/false "$tandem" check "$work/chk/ok.tdm" 2>"$work/chk/nocc.err"; then
            ok check-no-backend
        else
            bad check-no-backend "check needed the backend: $(tr '\n' ' ' <"$work/chk/nocc.err")"
        fi
    fi
fi

# ----------------------------------------------------------------- linter

if wanted lint; then
    if ! has_command lint; then
        skip_group lint "no lint command"
    else
        mkdir -p "$work/lint"
        cat >"$work/lint/issues.tdm" <<'TDM'
fn unused_helper(): f64 {
  return 1;
}

fn work(scale: f64): f64 {
  const doubled = scale * 2;
  let neverRead = 3;
  let target = 1;
  target = target;
  try {
    throw "boom";
  } catch (e) {
  }
  return doubled;
  println("after return");
}

fn shadow(scale: f64): f64 {
  const scale2 = 1;
  for (let i = 0; i < 1; i++) {
    const scale = 2;
    return scale;
  }
  return scale;
}

const used = work(2);
const shadowed = shadow(2);
println(used + shadowed);
TDM
        "$tandem" lint "$work/lint/issues.tdm" >"$work/lint/out.txt" 2>"$work/lint/err.txt"
        lint_status=$?
        if [ "$lint_status" != 0 ]; then
            bad lint-status "warnings alone changed the exit status ($lint_status)"
        else
            ok lint-warns
        fi
        for code in unused-binding unreachable-code self-assignment empty-catch shadowed-name; do
            if grep -q -- "\[$code\]" "$work/lint/err.txt"; then
                ok "lint-$code"
            else
                bad "lint-$code" "not reported: $(tr '\n' '|' <"$work/lint/err.txt")"
            fi
        done
        if grep -q "neverRead" "$work/lint/err.txt"; then
            ok lint-names-the-binding
        else
            bad lint-names-the-binding "the warning does not name the binding"
        fi
        if "$tandem" lint --deny "$work/lint/issues.tdm" >/dev/null 2>&1; then
            bad lint-deny "--deny exited 0 with warnings present"
        else
            ok lint-deny
        fi

        # A file with none of these problems stays quiet.
        cat >"$work/lint/clean.tdm" <<'TDM'
fn scale(x: f64, k: f64): f64 {
  const out = x * k;
  return out;
}
const value = scale(2, 3);
assert(value === 6);
TDM
        if "$tandem" lint --deny "$work/lint/clean.tdm" >"$work/lint/clean.out" 2>"$work/lint/clean.err" &&
            [ ! -s "$work/lint/clean.err" ]; then
            ok lint-clean
        else
            bad lint-clean "$(tr '\n' '|' <"$work/lint/clean.err")"
        fi

        # Directories are walked, in sorted order.
        if "$tandem" lint "$work/lint" 2>&1 | grep -q "issues.tdm"; then
            ok lint-directory
        else
            bad lint-directory "a directory argument found nothing"
        fi
    fi
fi


# -------------------------------------------------------------------- repl

if wanted repl; then
    if ! has_command repl; then
        skip_group repl "no repl command"
    else
        # An expression's value is printed; declarations persist.
        out=$(printf '1 + 2\nconst x = 5;\nx * 2\n:quit\n' | "$tandem" repl 2>"$work/repl.err")
        if [ "$out" = "3
10" ]; then
            ok repl-expressions
        else
            bad repl-expressions "got: $(printf '%s' "$out" | tr '\n' '|') $(tr '\n' '|' <"$work/repl.err")"
        fi

        # The value goes through the same formatter println uses.
        out=$(printf 'const o = { b: 1, a: "s" }\no\n:quit\n' | "$tandem" repl 2>/dev/null)
        # The value formatter is println's, not the REPL's: keys keep the
        # order the literal was written in and a string is quoted with '.
        case "$out" in
            "{ b: 1, a: 's' }")
                ok repl-formatter ;;
            *) bad repl-formatter "got: $out" ;;
        esac

        # A mistake does not end the session.
        out=$(printf 'nope\n2 + 2\n:quit\n' | "$tandem" repl 2>"$work/repl-err.err")
        if [ "$out" = "4" ] && grep -q "nope" "$work/repl-err.err"; then
            ok repl-survives-errors
        else
            bad repl-survives-errors "got: $(printf '%s' "$out" | tr '\n' '|'), stderr: $(tr '\n' '|' <"$work/repl-err.err")"
        fi

        # Interactive help and an orderly exit.
        out=$(printf ':help\n:quit\n' | "$tandem" repl 2>/dev/null)
        case "$out" in
            *:reset*:quit*) ok repl-help ;;
            *) bad repl-help "no help text: $out" ;;
        esac

        # :reload rebuilds the session's program from its source and says how
        # many lines it holds; an empty session has nothing to rebuild.
        out=$(printf 'const a = 2;\na * 3\n:reload\n:quit\n' | "$tandem" repl 2>&1)
        if [ "$out" = "$(printf '6\nreloaded 2 lines')" ]; then
            ok repl-reload
        else
            bad repl-reload "got: $(printf '%s' "$out" | tr '\n' '|')"
        fi
        out=$(printf ':reload\n:quit\n' | "$tandem" repl 2>&1)
        if [ "$out" = "nothing to reload" ]; then
            ok repl-reload-empty
        else
            bad repl-reload-empty "got: $(printf '%s' "$out" | tr '\n' '|')"
        fi

        # The keys below need a terminal and a pipe is not one: the pty driver
        # feeds them and the transcript is the evidence.
        driver="$here/repl-drive.py"
        if command -v python3 >/dev/null 2>&1 && [ -f "$driver" ]; then
            mkdir -p "$work/repl-pty/files"
            : >"$work/repl-pty/history"
            # Up recalls a command the previous session wrote to the file.
            TANDEM_HISTORY="$work/repl-pty/history" python3 "$driver" "$tandem" \
                'const kept = 41;\n' >/dev/null 2>&1
            TANDEM_HISTORY="$work/repl-pty/history" python3 "$driver" "$tandem" \
                '\x1b[A' '\n' 'kept + 1\n' >"$work/repl-pty/recall.out" 2>&1
            if tr -d '\r' <"$work/repl-pty/recall.out" | grep -qx '42'; then
                ok repl-history-recall
            else
                bad repl-history-recall "transcript: $(tr -d '\r' <"$work/repl-pty/recall.out" | tr '\n' '|')"
            fi
            # A unique identifier completes on the first Tab.
            TANDEM_HISTORY="$work/repl-pty/history" python3 "$driver" "$tandem" \
                'const total = 7;\n' 'tot\t' '\n' >"$work/repl-pty/tab.out" 2>&1
            if tr -d '\r' <"$work/repl-pty/tab.out" | grep -qx '7'; then
                ok repl-tab-identifier
            else
                bad repl-tab-identifier "transcript: $(tr -d '\r' <"$work/repl-pty/tab.out" | tr '\n' '|')"
            fi
            # Several matches extend to their common prefix, then list.
            TANDEM_HISTORY="$work/repl-pty/history" python3 "$driver" "$tandem" \
                'const alpha = 1;\n' 'const alpine = 2;\n' 'al\t' '\t' '\x03' \
                >"$work/repl-pty/list.out" 2>&1
            if tr -d '\r' <"$work/repl-pty/list.out" | grep -q 'alpha  alpine'; then
                ok repl-tab-list
            else
                bad repl-tab-list "transcript: $(tr -d '\r' <"$work/repl-pty/list.out" | tr '\n' '|')"
            fi
            # Inside a string, a path-shaped word completes a file name.
            : >"$work/repl-pty/files/hello.tdm"
            ( cd "$work/repl-pty/files" && TANDEM_HISTORY="$work/repl-pty/history" \
                python3 "$driver" "$tandem" 'const p = "./hel\t' '";\n' 'p\n' ) \
                >"$work/repl-pty/path.out" 2>&1
            if tr -d '\r' <"$work/repl-pty/path.out" | grep -qx './hello.tdm'; then
                ok repl-tab-path
            else
                bad repl-tab-path "transcript: $(tr -d '\r' <"$work/repl-pty/path.out" | tr '\n' '|')"
            fi
            # Backspace edits the line before it is submitted and :history
            # lists what earlier sessions ran.
            TANDEM_HISTORY="$work/repl-pty/history" python3 "$driver" "$tandem" \
                '12\x7f3\n' ':history\n' >"$work/repl-pty/edit.out" 2>&1
            if tr -d '\r' <"$work/repl-pty/edit.out" | grep -qx '13' && \
               tr -d '\r' <"$work/repl-pty/edit.out" | grep -q 'const total = 7;'; then
                ok repl-edit-line
            else
                bad repl-edit-line "transcript: $(tr -d '\r' <"$work/repl-pty/edit.out" | tr '\n' '|')"
            fi
        fi
    fi
fi

# ----------------------------------------------------------------- pkg

if wanted pkg; then
    if ! has_command pkg; then
        skip_group pkg "no pkg command"
    else
        mkdir -p "$work/pkgs/app" "$work/pkgs/liba" "$work/pkgs/libb"
        cat >"$work/pkgs/liba/package.tdm" <<'TDM'
# the leaves
name  = "liba"
entry = "main.tdm"
deps  = []
TDM
        printf 'export const a = 1;\n' >"$work/pkgs/liba/main.tdm"
        cat >"$work/pkgs/libb/package.tdm" <<'TDM'
name  = "libb"
entry = "main.tdm"
deps  = ["../liba"]
TDM
        printf 'export const b = 2;\n' >"$work/pkgs/libb/main.tdm"
        cat >"$work/pkgs/app/package.tdm" <<'TDM'
name  = "app"
entry = "main.tdm"
deps  = ["../libb", "../liba"]
TDM
        cat >"$work/pkgs/app/main.tdm" <<'TDM'
import { b } from "../libb/main.tdm";
println("app " + b);
TDM

        # Dependencies first, then the package naming them; a package that is
        # reached twice is loaded once.
        out=$("$tandem" pkg "$work/pkgs/app" 2>"$work/pkg.err")
        want="liba	$work/pkgs/liba/main.tdm
libb	$work/pkgs/libb/main.tdm
app	$work/pkgs/app/main.tdm"
        if [ "$out" = "$want" ]; then
            ok pkg-order
        else
            bad pkg-order "got: $(printf '%s' "$out" | tr '\n' '|') want: $(printf '%s' "$want" | tr '\n' '|')"
        fi

        # A cycle is an error that names the chain.
        mkdir -p "$work/cycle/one" "$work/cycle/two"
        printf 'name = "one"\nentry = "m.tdm"\ndeps = ["../two"]\n' >"$work/cycle/one/package.tdm"
        printf 'name = "two"\nentry = "m.tdm"\ndeps = ["../one"]\n' >"$work/cycle/two/package.tdm"
        printf 'println("one");\n' >"$work/cycle/one/m.tdm"
        printf 'println("two");\n' >"$work/cycle/two/m.tdm"
        if "$tandem" pkg "$work/cycle/one" >/dev/null 2>"$work/cycle.err"; then
            bad pkg-cycle "a cycle was accepted"
        elif grep -q "cycle" "$work/cycle.err"; then
            ok pkg-cycle
        else
            bad pkg-cycle "$(tr '\n' '|' <"$work/cycle.err")"
        fi

        # A dependency that is not there, and a directory with no manifest.
        mkdir -p "$work/missing/app"
        printf 'name = "app"\nentry = "m.tdm"\ndeps = ["../nothere"]\n' >"$work/missing/app/package.tdm"
        printf 'println("x");\n' >"$work/missing/app/m.tdm"
        if "$tandem" pkg "$work/missing/app" >/dev/null 2>"$work/missing.err"; then
            bad pkg-missing-dep "a missing dependency was accepted"
        elif grep -q "cannot find package" "$work/missing.err"; then
            ok pkg-missing-dep
        else
            bad pkg-missing-dep "$(tr '\n' '|' <"$work/missing.err")"
        fi
        mkdir -p "$work/bare"
        if "$tandem" pkg "$work/bare" >/dev/null 2>"$work/bare.err"; then
            bad pkg-no-manifest "a directory with no manifest was accepted"
        elif grep -q "package.tdm" "$work/bare.err"; then
            ok pkg-no-manifest
        else
            bad pkg-no-manifest "$(tr '\n' '|' <"$work/bare.err")"
        fi

        # A dependency named in package.tdm without a path is an installed
        # package, the same one a bare import resolves to: `tandem run <dir>`
        # loads it before the package that depends on it.
        mkdir -p "$work/barepkg/prefix/lib/greeter/src" "$work/barepkg/app"
        printf 'name = "greeter"\nentry = "src/api.tdm"\ndeps = []\n' \
            >"$work/barepkg/prefix/lib/greeter/package.tdm"
        printf 'export fn hello(): string { return "hi"; }\n' \
            >"$work/barepkg/prefix/lib/greeter/src/api.tdm"
        printf 'name = "app"\nentry = "main.tdm"\ndeps = ["greeter"]\n' \
            >"$work/barepkg/app/package.tdm"
        cat >"$work/barepkg/app/main.tdm" <<'TDM'
import { hello } from "greeter";
println(hello());
TDM
        if LOKI_PREFIX="$work/barepkg/prefix" "$tandem" run "$work/barepkg/app" \
                >"$work/barepkg.out" 2>"$work/barepkg.err"; then
            if grep -q "^hi$" "$work/barepkg.out"; then
                ok pkg-bare-dep
            else
                bad pkg-bare-dep "output: $(tr '\n' '|' <"$work/barepkg.out")"
            fi
        else
            bad pkg-bare-dep "$(tr '\n' '|' <"$work/barepkg.err")"
        fi

        # A bare dependency resolves through the loader path too: a package
        # installed in the project's vendor/ directory, with no loki prefix.
        mkdir -p "$work/vendorpkg/app/vendor/greeter/src"
        printf 'name = "greeter"\nentry = "src/lib.tdm"\ndeps = []\n' \
            >"$work/vendorpkg/app/vendor/greeter/package.tdm"
        printf 'export fn hello(): string { return "vendored"; }\n' \
            >"$work/vendorpkg/app/vendor/greeter/src/lib.tdm"
        printf 'name = "app"\nentry = "main.tdm"\ndeps = ["greeter"]\n' \
            >"$work/vendorpkg/app/package.tdm"
        cat >"$work/vendorpkg/app/main.tdm" <<'TDM'
import { hello } from "greeter";
println(hello());
TDM
        if LOKI_PREFIX="$work/vendorpkg/nope" "$tandem" pkg "$work/vendorpkg/app" \
                >"$work/vendorpkg.pkg" 2>"$work/vendorpkg.err"; then
            if grep -q "greeter	$work/vendorpkg/app/vendor/greeter/src/lib.tdm" "$work/vendorpkg.pkg"; then
                ok pkg-bare-dep-vendor
            else
                bad pkg-bare-dep-vendor "load order: $(tr '\n' '|' <"$work/vendorpkg.pkg")"
            fi
        else
            bad pkg-bare-dep-vendor "$(tr '\n' '|' <"$work/vendorpkg.err")"
        fi

        if LOKI_PREFIX="$work/vendorpkg/nope" "$tandem" run "$work/vendorpkg/app" \
                >"$work/vendorpkg.out" 2>"$work/vendorpkg.runerr"; then
            if grep -q "^vendored$" "$work/vendorpkg.out"; then
                ok pkg-bare-dep-vendor-run
            else
                bad pkg-bare-dep-vendor-run "output: $(tr '\n' '|' <"$work/vendorpkg.out")"
            fi
        else
            bad pkg-bare-dep-vendor-run "$(tr '\n' '|' <"$work/vendorpkg.runerr")"
        fi

        # A bare dependency that is nowhere names the command that installs it.
        mkdir -p "$work/nodep/app"
        printf 'name = "app"\nentry = "main.tdm"\ndeps = ["notinstalled"]\n' \
            >"$work/nodep/app/package.tdm"
        printf 'println("x");\n' >"$work/nodep/app/main.tdm"
        if LOKI_PREFIX="$work/nodep/nope" "$tandem" pkg "$work/nodep/app" \
                >/dev/null 2>"$work/nodep.err"; then
            bad pkg-bare-dep-missing "an uninstalled bare dependency was accepted"
        elif grep -q "loki add notinstalled" "$work/nodep.err"; then
            ok pkg-bare-dep-missing
        else
            bad pkg-bare-dep-missing "$(tr '\n' '|' <"$work/nodep.err")"
        fi

        # A bare dependency checked out beside the package walks upward like
        # the compiler's loader does, and a .tdm suffix names the same package.
        mkdir -p "$work/besidepkg/app" "$work/besidepkg/units"
        printf 'name = "units"\nentry = "main.tdm"\ndeps = []\n' \
            >"$work/besidepkg/units/package.tdm"
        printf 'export fn two(): f64 { return 2; }\n' >"$work/besidepkg/units/main.tdm"
        printf 'name = "app"\nentry = "main.tdm"\ndeps = ["units.tdm"]\n' \
            >"$work/besidepkg/app/package.tdm"
        printf 'import { two } from "units";\nprintln(two());\n' \
            >"$work/besidepkg/app/main.tdm"
        if LOKI_PREFIX="$work/besidepkg/nope" "$tandem" run "$work/besidepkg/app" \
                >"$work/besidepkg.out" 2>"$work/besidepkg.err"; then
            if grep -q "^2$" "$work/besidepkg.out"; then
                ok pkg-bare-dep-beside
            else
                bad pkg-bare-dep-beside "output: $(tr '\n' '|' <"$work/besidepkg.out")"
            fi
        else
            bad pkg-bare-dep-beside "$(tr '\n' '|' <"$work/besidepkg.err")"
        fi

        # Building a package directory builds its entry, with dependencies
        # initialised first.
        cat >"$work/pkgs/app/main.tdm" <<'TDM'
import { b } from "../libb/main.tdm";
println("app " + b);
TDM
        if "$tandem" run "$work/pkgs/app" >"$work/pkgrun.out" 2>"$work/pkgrun.err"; then
            if grep -q "app 2" "$work/pkgrun.out"; then
                ok pkg-run
            else
                bad pkg-run "output: $(tr '\n' '|' <"$work/pkgrun.out")"
            fi
        else
            bad pkg-run "$(tr '\n' '|' <"$work/pkgrun.err")"
        fi
    fi
fi

# ------------------------------------------------------- runtime cache level

if wanted cache; then
    # The runtime's objects are compiled at the level the program is asked for,
    # and that level is part of their cache key. Two levels in one cache
    # directory must therefore produce two entries, each of which runs.
    mkdir -p "$work/level"
    cat >"$work/level/p.tdm" <<'TDM'
const xs: f64[] = [];
for (let i = 0; i < 1000; i++) { xs.push(i * 2); }
let s = 0;
for (let i = 0; i < xs.length; i++) { s += xs[i]; }
println(s);
TDM
    cache="$work/level/cache"
    mkdir -p "$cache"
    if ! XDG_CACHE_HOME="$cache" "$tandem" build -O2 "$work/level/p.tdm" \
            -o "$work/level/p2" >"$work/level/b2.err" 2>&1; then
        bad cache-build-O2 "$(tr '\n' '|' <"$work/level/b2.err")"
    elif ! XDG_CACHE_HOME="$cache" "$tandem" build -O3 "$work/level/p.tdm" \
            -o "$work/level/p3" >"$work/level/b3.err" 2>&1; then
        bad cache-build-O3 "$(tr '\n' '|' <"$work/level/b3.err")"
    else
        # The runtime's objects live beside its IR, one directory per key; the
        # IR is generated at a fixed level and shared, the objects are not.
        n=0
        for d in "$cache"/tandem/runtime-*; do
            [ -d "$d" ] && compgen -G "$d/*.o" >/dev/null && n=$((n + 1))
        done
        if [ "$n" -ne 2 ]; then
            bad cache-keys "expected one runtime cache entry per level, found $n"
        else
            ok cache-keys
        fi
        out2=$("$work/level/p2" 2>&1)
        out3=$("$work/level/p3" 2>&1)
        if [ "$out2" = "999000" ] && [ "$out3" = "999000" ]; then
            ok cache-runs
        else
            bad cache-runs "-O2 printed [$out2], -O3 printed [$out3], both must print 999000"
        fi
    fi

    # `tandem run` keeps the binary it built under a key of the program's
    # content: the same program with the same flags runs the cached binary,
    # and an edited line is a different key. A cached binary is handed the
    # arguments of this run, not those of the run that built it.
    printf 'println("first");\n' >"$work/level/r.tdm"
    out1=$(XDG_CACHE_HOME="$cache" "$tandem" run "$work/level/r.tdm" 2>&1)
    out2=$(XDG_CACHE_HOME="$cache" "$tandem" run "$work/level/r.tdm" 2>&1)
    printf 'println("second");\n' >"$work/level/r.tdm"
    out3=$(XDG_CACHE_HOME="$cache" "$tandem" run "$work/level/r.tdm" 2>&1)
    if [ "$out1" = "first" ] && [ "$out2" = "first" ] && [ "$out3" = "second" ]; then
        ok run-cache-content
    else
        bad run-cache-content "got [$out1] [$out2] [$out3], want first first second"
    fi
    n=0
    for d in "$cache"/tandem/run-*; do
        [ -x "$d/prog" ] && n=$((n + 1))
    done
    if [ "$n" -eq 2 ]; then
        ok run-cache-keys
    else
        bad run-cache-keys "expected one run entry per program content, found $n"
    fi
    printf 'println(argv[0]);\n' >"$work/level/a.tdm"
    a1=$(XDG_CACHE_HOME="$cache" "$tandem" run "$work/level/a.tdm" one 2>&1)
    a2=$(XDG_CACHE_HOME="$cache" "$tandem" run "$work/level/a.tdm" two 2>&1)
    if [ "$a1" = "one" ] && [ "$a2" = "two" ]; then
        ok run-cache-args
    else
        bad run-cache-args "got [$a1] [$a2], want one two"
    fi
    # --keep asks for the generated IR beside the binary, so it is never served
    # from the cache.
    k1=$(XDG_CACHE_HOME="$cache" "$tandem" run --keep "$work/level/r.tdm" 2>&1)
    if [ "$k1" = "second" ]; then
        ok run-keep
    else
        bad run-keep "got [$k1], want second"
    fi

    # `tandem build` keeps the binary it linked under the same content key:
    # the second build of the same program with the same flags is served from
    # the cache, and the output path is the caller's own file each time.
    bcache="$work/level/bcache"
    mkdir -p "$bcache" "$work/level/bout"
    runs=0
    rb=0
    for d in "$bcache"/tandem/build-*; do [ -x "$d/prog" ] && rb=$((rb + 1)); done
    printf 'println("built");\n' >"$work/level/b.tdm"
    if ! XDG_CACHE_HOME="$bcache" "$tandem" build "$work/level/b.tdm" \
            -o "$work/level/bout/one" >"$work/level/b1.err" 2>&1; then
        bad build-cache-cold "$(tr '\n' '|' <"$work/level/b1.err")"
    elif ! XDG_CACHE_HOME="$bcache" "$tandem" build "$work/level/b.tdm" \
            -o "$work/level/bout/two" >"$work/level/b2.err" 2>&1; then
        bad build-cache-warm "$(tr '\n' '|' <"$work/level/b2.err")"
    else
        o1=$("$work/level/bout/one" 2>&1)
        o2=$("$work/level/bout/two" 2>&1)
        for d in "$bcache"/tandem/build-*; do [ -x "$d/prog" ] && runs=$((runs + 1)); done
        if [ "$o1" = "built" ] && [ "$o2" = "built" ] && [ "$runs" -eq 1 ]; then
            ok build-cache-hit
        else
            bad build-cache-hit "printed [$o1] [$o2] with $runs build entries, want built built with 1"
        fi
    fi

    # An edited source is a different key and the new binary prints the new
    # text; `-O2` beside the default `-O3` is another entry for the same source.
    printf 'println("edited");\n' >"$work/level/b.tdm"
    if ! XDG_CACHE_HOME="$bcache" "$tandem" build "$work/level/b.tdm" \
            -o "$work/level/bout/edit" >"$work/level/b3.err" 2>&1; then
        bad build-cache-content "$(tr '\n' '|' <"$work/level/b3.err")"
    else
        oe=$("$work/level/bout/edit" 2>&1)
        printf 'println("edited");\n' >"$work/level/b.tdm"
        if ! XDG_CACHE_HOME="$bcache" "$tandem" build -O2 "$work/level/b.tdm" \
                -o "$work/level/bout/fast" >"$work/level/b4.err" 2>&1; then
            bad build-cache-flags "$(tr '\n' '|' <"$work/level/b4.err")"
        else
            n=0
            for d in "$bcache"/tandem/build-*; do [ -x "$d/prog" ] && n=$((n + 1)); done
            if [ "$oe" = "edited" ] && [ "$n" -eq 3 ]; then
                ok build-cache-content
                ok build-cache-flags
            else
                bad build-cache-content "printed [$oe] with $n entries, want edited with 3"
            fi
        fi
    fi

    # A changed compiler is a different key: a copy of the compiler with one
    # byte added builds into an entry of its own instead of reusing the one
    # the real compiler wrote.
    cp "$tandem" "$work/level/tandem-copy"
    printf '\0' >>"$work/level/tandem-copy"
    chmod 755 "$work/level/tandem-copy"
    printf 'println("rebuilt");\n' >"$work/level/b.tdm"
    if ! XDG_CACHE_HOME="$bcache" "$work/level/tandem-copy" build "$work/level/b.tdm" \
            -o "$work/level/bout/copy" >"$work/level/b5.err" 2>&1; then
        bad build-cache-rebuilt "$(tr '\n' '|' <"$work/level/b5.err")"
    else
        n=0
        for d in "$bcache"/tandem/build-*; do [ -x "$d/prog" ] && n=$((n + 1)); done
        oc=$("$work/level/bout/copy" 2>&1)
        if [ "$n" -eq 4 ] && [ "$oc" = "rebuilt" ]; then
            ok build-cache-rebuilt
        else
            bad build-cache-rebuilt "printed [$oc] with $n entries, want rebuilt with 4"
        fi
    fi

    # --keep asks for the merged runtime beside the output, so it compiles and
    # is never served from the cache.
    if XDG_CACHE_HOME="$bcache" "$tandem" build --keep "$work/level/b.tdm" \
            -o "$work/level/bout/kept" >"$work/level/b6.err" 2>&1 &&
        [ -f "$work/level/bout/kept.merged.bc" ]; then
        ok build-keep
    else
        bad build-keep "expected kept.merged.bc beside the output: $(tr '\n' '|' <"$work/level/b6.err")"
    fi

fi

# ---------------------------------------------------------------- toolchain
#
# The release ships clang and ld.lld in toolchain/ beside the compiler, and the
# compiler prefers them to anything on the PATH and names its own ld.lld to the
# driver. A stub bundle records what it was handed and must see its own clang
# and its own ld.lld on the link line.

if wanted toolchain; then
    real_clang=$(command -v clang 2>/dev/null || true)
    real_lld=$(command -v ld.lld 2>/dev/null || true)
    if [ -z "$real_clang" ] || [ -z "$real_lld" ]; then
        skip_group toolchain "needs clang and ld.lld on PATH"
    else
        tc="$work/tc"
        mkdir -p "$tc/bin"
        cat >"$tc/bin/clang" <<STUB
#!/bin/sh
printf '%s\n' "\$0 \$*" >> "$tc/log"
exec "$real_clang" "\$@"
STUB
        chmod 755 "$tc/bin/clang"
        ln -s "$real_lld" "$tc/bin/ld.lld"
        printf 'println("hi");\n' >"$tc/hello.tdm"
        : >"$tc/log"
        if ! env -u TANDEM_CC -u TANDEM_LD TANDEM_TOOLCHAIN="$tc" \
                "$tandem" build "$tc/hello.tdm" -o "$tc/hello" \
                >"$tc/build.out" 2>&1; then
            bad toolchain-build "$(tr '\n' '|' <"$tc/build.out")"
        else
            if grep -qF -- "$tc/bin/clang" "$tc/log" &&
                grep -qF -- "--ld-path=$tc/bin/ld.lld" "$tc/log"; then
                ok toolchain-bundle
            else
                bad toolchain-bundle "the bundled clang or ld.lld was not used: $(tr '\n' '|' <"$tc/log")"
            fi
            if [ "$("$tc/hello")" = "hi" ]; then
                ok toolchain-runs
            else
                bad toolchain-runs "the built program did not print hi"
            fi
        fi
        # TANDEM_LD=native still overrides the choice: no linker flag reaches clang.
        : >"$tc/log"
        if env -u TANDEM_CC TANDEM_LD=native TANDEM_TOOLCHAIN="$tc" \
                "$tandem" build "$tc/hello.tdm" -o "$tc/hello-native" \
                >"$tc/native.err" 2>&1; then
            if grep -qE -- '--ld-path=|-fuse-ld=' "$tc/log"; then
                bad toolchain-native "TANDEM_LD=native still passed a linker flag"
            else
                ok toolchain-native
            fi
        else
            bad toolchain-native "$(tr '\n' '|' <"$tc/native.err")"
        fi
    fi
fi

# ------------------------------------------------------------------------ wasm
#
# `tandem wasm` builds a wasm32-wasip1 module and the playground's WASI shim
# runs it in node, exactly as the page does. This group needs a wasi-sysroot
# (TANDEM_WASI_SYSROOT, or the default ~/.local/opt/wasi path) and node; it
# skips cleanly elsewhere rather than failing for a missing toolchain. The
# wasm-audit group beside it needs neither and always runs.

# ------------------------------------------------------------ x64 runtime calls
#
# The own backend's runtime call unit: the canonical runtime function list,
# System V marshalling, result handling and the safepoint predicate, exercised
# against every entry in its table with the x64 helpers captured as text.

if wanted x64-rt; then
    cc=${CC:-cc}
    if out=$($cc -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter \
        -I "$root/compiler" -I "$root" \
        -fsyntax-only "$root/tests/x64_rt_signatures.c" 2>&1) &&
        out=$($cc -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter \
        -I "$root/compiler" -I "$root" \
        -o "$work/x64_rt_test" "$root/tests/x64_rt_test.c" \
        "$root/compiler/x64_rt.c" "$root/compiler/ir.c" 2>&1); then
        if out=$("$work/x64_rt_test" 2>&1); then
            ok "x64_rt ($out)"
        else
            bad x64_rt "$(printf '%s' "$out" | tr '\n' ' ')"
        fi
    else
        bad "x64_rt (build)" "$(printf '%s' "$out" | tr '\n' ' ')"
    fi
fi

if wanted wasm; then
    wasm_sysroot=${TANDEM_WASI_SYSROOT:-}
    if [ -z "$wasm_sysroot" ] && [ -d "$HOME/.local/opt/wasi/wasi-sysroot-35.0+m" ]; then
        wasm_sysroot="$HOME/.local/opt/wasi/wasi-sysroot-35.0+m"
    fi
    if ! command -v node >/dev/null 2>&1; then
        skip_group wasm "needs node"
    elif [ -z "$wasm_sysroot" ] || [ ! -d "$wasm_sysroot" ]; then
        skip_group wasm "needs TANDEM_WASI_SYSROOT (wasi-sysroot 35)"
    else
        wasm_dir="$work/wasm"
        mkdir -p "$wasm_dir"
        wasm_env=(TANDEM_WASI_SYSROOT="$wasm_sysroot")
        if [ -z "${TANDEM_WASI_RESOURCE_DIR:-}" ] && [ -d "$HOME/.local/opt/wasi/clang-res" ]; then
            wasm_env+=(TANDEM_WASI_RESOURCE_DIR="$HOME/.local/opt/wasi/clang-res")
        fi
        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-toon.tdm" -o "$wasm_dir/toon.wasm" \
                >"$wasm_dir/build.out" 2>&1; then
            bad wasm-link "$(tr '\n' '|' <"$wasm_dir/build.out")"
        else
            ok wasm-link
            out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/toon.wasm" 2>&1 || true)
            if [ "$out" = "toon ok" ]; then
                ok wasm-toon
            else
                bad wasm-toon "the wasm TOON program printed: $(printf '%s' "$out" | tr '\n' '|')"
            fi
        fi
        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-no-fs.tdm" -o "$wasm_dir/no-fs.wasm" \
                >"$wasm_dir/no-fs.build" 2>&1; then
            bad wasm-no-fs-build "$(tr '\n' '|' <"$wasm_dir/no-fs.build")"
        else
            nofs_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/no-fs.wasm" 2>&1 || true)
            case "$nofs_out" in
                *"filesystem is not available in the wasm build"*)
                    ok wasm-no-fs ;;
                *)
                    bad wasm-no-fs "stub message missing: $(printf '%s' "$nofs_out" | tr '\n' '|')" ;;
            esac
        fi
        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-async.tdm" -o "$wasm_dir/async.wasm" \
                >"$wasm_dir/async.build" 2>&1; then
            bad wasm-async-build "$(tr '\n' '|' <"$wasm_dir/async.build")"
        else
            async_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/async.wasm" 2>&1 || true)
            if [ "$async_out" = "async ok" ]; then
                ok wasm-async
            else
                bad wasm-async "the wasm async program printed: $(printf '%s' "$async_out" | tr '\n' '|')"
            fi
        fi
        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-args.tdm" -o "$wasm_dir/args.wasm" \
                >"$wasm_dir/args.build" 2>&1; then
            bad wasm-args-build "$(tr '\n' '|' <"$wasm_dir/args.build")"
        else
            args_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/args.wasm" 12 two 2>&1 || true)
            if [ "$args_out" = "args ok 12,two" ]; then
                ok wasm-args
            else
                bad wasm-args "the wasm args program printed: $(printf '%s' "$args_out" | tr '\n' '|')"
            fi
        fi
        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-fetch.tdm" -o "$wasm_dir/fetch.wasm" \
                >"$wasm_dir/fetch.build" 2>&1; then
            bad wasm-fetch-build "$(tr '\n' '|' <"$wasm_dir/fetch.build")"
        else
            fetch_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/fetch.wasm" 2>&1 || true)
            if [ "$fetch_out" = "fetch ok" ]; then
                ok wasm-fetch
            else
                bad wasm-fetch "the wasm fetch program printed: $(printf '%s' "$fetch_out" | tr '\n' '|')"
            fi
        fi
        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-fetch-stream.tdm" -o "$wasm_dir/stream.wasm" \
                >"$wasm_dir/stream.build" 2>&1; then
            bad wasm-fetch-stream-build "$(tr '\n' '|' <"$wasm_dir/stream.build")"
        else
            stream_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/stream.wasm" 2>&1 || true)
            case "$stream_out" in
                stream\ ok\ chunks=*\ total=131072) ok wasm-fetch-stream ;;
                *) bad wasm-fetch-stream "the wasm stream program printed: $(printf '%s' "$stream_out" | tr '\n' '|')" ;;
            esac
        fi
        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-gc.tdm" -o "$wasm_dir/gc.wasm" \
                >"$wasm_dir/gc.build" 2>&1; then
            bad wasm-gc-build "$(tr '\n' '|' <"$wasm_dir/gc.build")"
        else
            gc_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/gc.wasm" 2>&1 || true)
            gc_runs=$(printf '%s' "$gc_out" | sed -n 's/.*runs=\([0-9]*\).*/\1/p')
            gc_live=$(printf '%s' "$gc_out" | sed -n 's/.*live=\([0-9]*\).*/\1/p')
            gc_wasm=$(printf '%s' "$gc_out" | sed -n 's/.*wasm=\([0-9]*\).*/\1/p')
            if [ -n "$gc_runs" ] && [ -n "$gc_live" ] && [ -n "$gc_wasm" ] &&
               [ "$gc_runs" -gt 0 ] && [ "$gc_live" -lt 2097152 ] && [ "$gc_wasm" -lt 8388608 ]; then
                ok wasm-gc
            else
                bad wasm-gc "unexpected collector numbers: $(printf '%s' "$gc_out" | tr '\n' '|')"
            fi
        fi
        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-core.tdm" -o "$wasm_dir/core.wasm" \
                >"$wasm_dir/core.build" 2>&1; then
            bad wasm-core-build "$(tr '\n' '|' <"$wasm_dir/core.build")"
        else
            core_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/core.wasm" 2>&1)
            core_rc=$?
            if [ "$core_rc" -eq 21 ] && [ -z "$core_out" ]; then
                ok wasm-core
            else
                bad wasm-core "core module exit $core_rc, output: $(printf '%s' "$core_out" | tr '\n' '|')"
            fi
            core_imports=$(node -e 'const fs=require("fs");const m=new WebAssembly.Module(fs.readFileSync(process.argv[1]));console.log(WebAssembly.Module.imports(m).map(i=>i.module+"."+i.name).join("\n"))' "$wasm_dir/core.wasm" 2>&1)
            if ! printf '%s\n' "$core_imports" | grep -q '^tandem\.'; then
                ok wasm-core-no-runtime
            else
                bad wasm-core-no-runtime "core module imports runtime hosts: $(printf '%s' "$core_imports" | grep '^tandem\.' | head -3)"
            fi
        fi

        sed '/^#!\[no_std\]/d' "$here/tooling/fixtures/wasm-core.tdm" >"$wasm_dir/core-flag.tdm"
        if ! env "${wasm_env[@]}" "$tandem" wasm --tier core \
                "$wasm_dir/core-flag.tdm" -o "$wasm_dir/core-flag.wasm" \
                >"$wasm_dir/core-flag.build" 2>&1; then
            bad wasm-core-flag-build "$(tr '\n' '|' <"$wasm_dir/core-flag.build")"
        else
            core_flag_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/core-flag.wasm" 2>&1)
            core_flag_rc=$?
            if [ "$core_flag_rc" -eq 21 ] && [ -z "$core_flag_out" ]; then
                ok wasm-core-flag
            else
                bad wasm-core-flag "core module exit $core_flag_rc, output: $(printf '%s' "$core_flag_out" | tr '\n' '|')"
            fi
        fi

        if ! env "${wasm_env[@]}" "$tandem" wasm \
                "$here/tooling/fixtures/wasm-alloc.tdm" -o "$wasm_dir/alloc.wasm" \
                >"$wasm_dir/alloc.build" 2>&1; then
            bad wasm-alloc-build "$(tr '\n' '|' <"$wasm_dir/alloc.build")"
        else
            alloc_out=$(node "$root/playground/run-wasm.mjs" "$wasm_dir/alloc.wasm" 2>&1)
            alloc_rc=$?
            if [ "$alloc_rc" -eq 0 ] && [ -z "$alloc_out" ]; then
                ok wasm-alloc
            else
                bad wasm-alloc "alloc module exit $alloc_rc, output: $(printf '%s' "$alloc_out" | tr '\n' '|')"
            fi
        fi
    fi
fi

# ----------------------------------------------------------------- wasm audit
#
# The wasm build compiles a fixed source subset (WASM_RUNTIME_SOURCES in
# compiler/build.c) and stubs the rest in runtime/wasm.c. builtins.c dispatches
# every host object by a `tandem_<name>_method` symbol, so a host added to the
# native runtime without a decision for wasm only fails when someone tries a
# wasm build, at the link step. This check makes that decision visible here:
# every dispatch symbol builtins.c names must be defined by a file in the wasm
# source list or in runtime/wasm.c.

if wanted wasm-audit; then
    audit_dir="$work/wasm-audit"
    mkdir -p "$audit_dir"
    awk '
        /WASM_RUNTIME_SOURCES\[\] = \{/ { inside = 1 }
        inside { print }
        inside && /};/ { exit }
    ' "$root/compiler/build.c" | grep -oE '"[A-Za-z0-9_]+\.c"' | tr -d '"' >"$audit_dir/sources"
    grep -oE 'tandem_[a-z0-9_]+_method\b' "$root/runtime/builtins.c" | sort -u >"$audit_dir/referenced"
    : >"$audit_dir/defined"
    while IFS= read -r src; do
        [ -f "$root/runtime/$src" ] || continue
        grep -oE '^[A-Za-z_][A-Za-z0-9_ *]*tandem_[a-z0-9_]+_method\(' "$root/runtime/$src" |
            grep -oE 'tandem_[a-z0-9_]+_method\b' >>"$audit_dir/defined"
    done <"$audit_dir/sources"
    sort -u -o "$audit_dir/defined" "$audit_dir/defined"
    missing=$(comm -23 "$audit_dir/referenced" "$audit_dir/defined" | tr '\n' ' ')
    if [ -z "$missing" ]; then
        ok wasm-host-methods
    else
        bad wasm-host-methods "not in WASM_RUNTIME_SOURCES or runtime/wasm.c: $missing"
    fi
fi

# ------------------------------------------------------------------- version
#
# `VERSION` is the one version string in the tree, and the two places a person
# reads it -- `tandem --version` and `os.versions.tandem` -- come from headers
# the Makefile generates out of it. This fails when any of them disagrees, which
# is the only way the number can drift from the tag a release is cut on.
#
# A snapshot build carries X.Y.Z-SNAPSHOT-N, the same grammar the release
# workflow's preflight accepts, so a tag matches the string it is cut on.

if wanted version; then
    declared=$(tr -d '[:space:]' <"$root/VERSION" 2>/dev/null || true)
    if ! printf '%s' "$declared" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+(-SNAPSHOT-[0-9]+)?$'; then
        bad version-file "VERSION holds [$declared], which is not X.Y.Z or X.Y.Z-SNAPSHOT-N"
    else
        ok version-file
    fi

    if out=$("$tandem" --version 2>&1); then rc=0; else rc=$?; fi
    if [ "$rc" != 0 ]; then
        bad version-flag "tandem --version exited $rc: $(printf '%s' "$out" | tr '\n' ' ')"
    elif [ "$out" != "tandem $declared" ]; then
        bad version-flag "tandem --version printed [$out]; VERSION holds [$declared]"
    else
        ok version-flag
    fi

    # A bare `tandem` still prints its usage, and answers 0: `--version` is
    # settled before the argument parser and adds nothing to that text.
    if out=$("$tandem" 2>&1) && [ "$(printf '%s' "$out" | head -1)" = \
            'Usage: tandem <command> [options] <file.tdm>' ]; then
        ok version-usage
    else
        bad version-usage "bare tandem did not print its usage: $(printf '%s' "$out" | head -1)"
    fi
fi


# ----------------------------------------------------------------- families
#
# The family register: every `M_<FAM>_MIN` .. `M_<FAM>_MAX` family the id enum
# declares is whole -- its members have ids, a dispatcher answers them, the
# router's own ranges are mirrored in method_is_host and in_family_range, and a
# family that owns a host object is named by a document. The surface register
# compares the four descriptions of the *members*; this asks the family-shaped
# question it cannot see, which is whether a family exists and answers nothing.
#
# Its controls live in tests/families-selftest.mjs: a fake family is declared in
# a copy of the tree and each site has to red by name. A register that cannot be
# made to fail is a register nobody knows the shape of.

if wanted families; then
    if ! command -v node >/dev/null 2>&1; then
        skip_group families "no node here (tests/differential needs one too)"
    else
        if out=$(node "$root/tests/hostfamilies.mjs" "$root" 2>&1); then
            ok families-register
            printf '      %s\n' "$out"
        else
            bad families-register "$(printf '%s' "$out" | tr '\n' '|')"
        fi
        while IFS= read -r line; do
            case $line in
                ok\ *) ok "families-controls ${line#ok    }" ;;
                FAIL\ *) bad "families-controls ${line#FAIL  }" "the control did not catch its break" ;;
                *) [ -n "$line" ] && printf '      %s\n' "$line" ;;
            esac
        done <<<"$(node "$root/tests/families-selftest.mjs" "$root" 2>&1)"
    fi
fi

# ------------------------------------------------------------------ surface
#
# The host surface register: four descriptions of one surface -- the ids in
# tests/hostids.txt, the member table in compiler/builtins.c, the router in
# runtime/builtins.c, and what README.md and docs/ tell a user -- asserted to
# describe the same methods. See tests/hostsurface.mjs for the three ways they
# can disagree.
#
# It is a reader like any other reader, so it has controls: a copy of the tree is
# broken in four ways, one per direction, and each must be caught and named. A
# register that cannot be made to fail is a register nobody knows the shape of.

if wanted surface; then
    if ! command -v node >/dev/null 2>&1; then
        skip_group surface "no node here (tests/differential needs one too)"
    else
        if out=$(node "$root/tests/hostsurface.mjs" "$root" 2>&1); then
            ok surface-register
            printf '      %s\n' "$out"
        else
            bad surface-register "$(printf '%s' "$out" | tr '\n' '|')"
        fi

        # A copy of what the register reads, small enough to mutate four times.
        surf=$work/surface
        mkdir -p "$surf/tests" "$surf/compiler" "$surf/runtime" "$surf/docs"
        cp "$root/tests/hostids.txt" "$root/tests/surface-exempt.txt" \
           "$root/tests/hostids.c" "$surf/tests/"
        cp "$root/compiler/builtins.c" "$surf/compiler/"
        cp "$root/runtime/builtins.c" "$root/runtime/tandem.h" "$root/runtime/hostmethods.h" "$surf/runtime/"
        cp "$root/SPEC.md" "$root/README.md" "$surf/"
        cp "$root"/docs/*.md "$surf/docs/"

        # The control: the copy as it stands must pass, or every mutation below
        # would be "caught" by whatever else is wrong with it.
        if node "$root/tests/hostsurface.mjs" "$surf" >"$work/surface-copy.out" 2>&1; then
            ok surface-copy
        else
            bad surface-copy "$(tr '\n' '|' <"$work/surface-copy.out")"
        fi

        # 1. a method with no dispatcher: the fifth edit, from the surface side.
        sed -i.bak 's/id >= M_DNS_MIN && id <= M_DNS_MAX/0/' "$surf/runtime/builtins.c"
        if node "$root/tests/hostsurface.mjs" "$surf" 2>&1 | grep -q 'routing: .* no dispatcher answers.*dns.lookup'; then
            ok surface-catches-unrouted
        else
            bad surface-catches-unrouted "a removed router branch was not reported as no dispatcher"
        fi
        mv "$surf/runtime/builtins.c.bak" "$surf/runtime/builtins.c"

        # 2. a documented method the compiler does not have.
        printf '\n`fs.notAMethod(...)` is not a method.\n' >>"$surf/docs/filesystem.md"
        if node "$root/tests/hostsurface.mjs" "$surf" 2>&1 | grep -q 'documented: .*fs\.notAMethod'; then
            ok surface-catches-documented-absent
        else
            bad surface-catches-documented-absent "a name in a document with no member behind it was not reported"
        fi
        sed -i.bak '$d' "$surf/docs/filesystem.md"
        mv "$surf/docs/filesystem.md.bak" "$surf/docs/filesystem.md"

        # 3. the guard's family list drifting from the router: the drift this
        #    register found on its first run.
        sed -i.bak 's/id >= M_NET2_MIN && id <= M_NET2_MAX/0/' "$surf/tests/hostids.c"
        if node "$root/tests/hostsurface.mjs" "$surf" 2>&1 | grep -q 'mirror: tests/hostids.c in_family_range lacks'; then
            ok surface-catches-mirror-drift
        else
            bad surface-catches-mirror-drift "a range the router dispatches by, missing from in_family_range, was not reported"
        fi
        mv "$surf/tests/hostids.c.bak" "$surf/tests/hostids.c"

        # 4. an exemption with no reason.
        printf 'fs.readFileSync\n' >>"$surf/tests/surface-exempt.txt"
        if node "$root/tests/hostsurface.mjs" "$surf" 2>&1 | grep -q 'exemptions: .* name(s*\b'; then
            ok surface-catches-unreasoned-exemption
        else
            if node "$root/tests/hostsurface.mjs" "$surf" 2>&1 | grep -q 'no reason'; then
                ok surface-catches-unreasoned-exemption
            else
                bad surface-catches-unreasoned-exemption "an exemption line without a reason was accepted"
            fi
        fi
    fi
fi

# ---------------------------------------------------------------- receivers
#
# The receiver register: the language's own values -- a string, an array, a
# f64, a boolean and the Array object -- described once by the compiler's
# tables and once by the runtime's, asserted to describe the same surface. A
# typed call never consults these tables; a call on a value whose type the
# checker cannot name is bound by name at run time, and needs the name table, the
# family predicate and a dispatcher arm to agree before it answers.
#
# See tests/receivers.mjs for the four ways the descriptions can disagree. Its
# controls live in tests/receivers-selftest.mjs: a copy of the tree is broken
# once per site and each break has to be caught and named.

if wanted receivers; then
    if ! command -v node >/dev/null 2>&1; then
        skip_group receivers "no node here (tests/differential needs one too)"
    else
        if out=$(node "$root/tests/receivers.mjs" "$root" 2>&1); then
            ok receivers-register
            printf '      %s\n' "$out"
        else
            bad receivers-register "$(printf '%s' "$out" | tr '\n' '|')"
        fi
        while IFS= read -r line; do
            case $line in
                ok\ *) ok "receivers-controls ${line#ok    }" ;;
                FAIL\ *) bad "receivers-controls ${line#FAIL  }" "the control did not catch its break" ;;
                *) [ -n "$line" ] && printf '      %s\n' "$line" ;;
            esac
        done <<<"$(node "$root/tests/receivers-selftest.mjs" "$root" 2>&1)"
    fi
fi

# ---------------------------------------------------------------------- ids
#
# The host and method ids, and the host tags: no two names may share a f64,
# or a call dispatches to whatever else holds it. This is the check that would
# have caught a nineteen-entry run walking onto an id another family had
# already claimed, and it walks the tag list in runtime/tandem.h the same way.

if wanted ids; then
    if ! ${CC:-cc} -std=c11 -I "$root/runtime" "$root/tests/hostids.c" \
            -o "$work/hostids" >"$work/hostids.err" 2>&1; then
        bad hostids-build "$(tr '\n' '|' <"$work/hostids.err")"
    elif ! out=$("$work/hostids" 2>&1); then
        bad hostids-unique "$(printf '%s' "$out" | tr '\n' '|')"
    elif ! "$work/hostids" --print >"$work/manifest.now" 2>&1; then
        bad hostids-manifest "hostids --print failed: $(tr '\n' '|' <"$work/manifest.now")"
    elif ! diff -u "$root/tests/hostids.txt" "$work/manifest.now" >"$work/manifest.diff" 2>&1; then
        # The manifest is the guarantee that no id moves: uniqueness alone lets a
        # renumber pass, and the numbers are first-come with other people's code
        # and cases depending on them. A new id appends its line here in the same
        # commit; an existing line never changes.
        bad hostids-manifest "an id was added, removed or renumbered -- add the new pair to tests/hostids.txt, never renumber an existing one: $(grep -E '^[-+][A-Z]' "$work/manifest.diff" | head -6 | tr '\n' ' ')"
    elif ! "$work/hostids" --check "$root" >"$work/routing.out" 2>&1; then
        # An id can be unique and in the manifest and still be uncallable: the
        # dispatch lists in tandem.h and builtins.c are hand-written too, and a
        # missing one only shows up as "unknown method" when a case runs.
        bad hostids-routing "$(tr '\n' '|' <"$work/routing.out")"
    else
        ok hostids-unique
        ok hostids-manifest
        ok hostids-routing
    fi

fi

# ------------------------------------------------------------- family merge
#
# The property a namespace PR actually needs, stated as the merge that used to
# cost five cycles: adding a family, and adding a method to an existing family,
# must not edit a line the other one edits. C needs some line to name each
# family, so this cannot be true by construction; what it can be is checked, by
# running the merge. Two copies of the two files -- one carrying a new family
# end to end, one carrying a new method on the string family -- are merged with
# `git merge-file`, and the result must carry both additions with no conflict.
#
# A second pair is merged as a negative control: two new families, each
# appending a row at the tail of the same list, must conflict. Without that, a
# clean first merge would prove only that the check does nothing.
if wanted family-merge; then
    dir=$work/family
    mkdir -p "$dir"
    cp "$root/runtime/hostmethods.h" "$dir/base.h"
    cp "$root/compiler/builtins.c" "$dir/base.c"

    # A namespace PR: one row in the id list, one table in ALL_TABLES.
    awk '{ print } /X\(M_SQLITE_VERSION, 1113\)/ { print "    X(M_SYNTHA_FIRST, 1200) \\" }' \
        "$dir/base.h" >"$dir/ns.h"
    awk '{ print } /SQLITE_METHODS, NULL,/ { print "    SYNTHA_METHODS," }' \
        "$dir/base.c" >"$dir/ns.c"

    # A feature PR on an existing family: one row inside the string region, one
    # row in the string method table.
    awk '{ print } /X\(M_STR_REPLACEALL, 23\)/ { print "    X(M_STR_SYNTH, 1201) \\" }' \
        "$dir/base.h" >"$dir/feat.h"
    awk '{ print } /M_STR_REPLACEALL, FAM_STR/ { print "    {\"synthetic\", M_STR_SYNTH, FAM_STR, ret_string, false}," }' \
        "$dir/base.c" >"$dir/feat.c"

    if ! git merge-file -p "$dir/ns.h" "$dir/base.h" "$dir/feat.h" >"$dir/merged.h" 2>"$dir/merge.err"; then
        bad family-merge "a new family and a new string method conflict in runtime/hostmethods.h: $(tr '\n' ' ' <"$dir/merge.err")"
    elif ! git merge-file -p "$dir/ns.c" "$dir/base.c" "$dir/feat.c" >"$dir/merged.c" 2>"$dir/merge.err"; then
        bad family-merge "a new family and a new string method conflict in compiler/builtins.c: $(tr '\n' ' ' <"$dir/merge.err")"
    elif ! grep -q M_SYNTHA_FIRST "$dir/merged.h" || ! grep -q M_STR_SYNTH "$dir/merged.h" ||
        ! grep -q SYNTHA_METHODS "$dir/merged.c" || ! grep -q '"synthetic"' "$dir/merged.c"; then
        bad family-merge "the merge was clean but lost one of the two additions"
    else
        ok family-merge
    fi

    # Negative control: two new families, both appending at the tail.
    awk '{ print } /X\(M_SQLITE_VERSION, 1113\)/ { print "    X(M_SYNTHB_FIRST, 1202) \\" }' \
        "$dir/base.h" >"$dir/ns2.h"
    if git merge-file -p "$dir/ns.h" "$dir/base.h" "$dir/ns2.h" >"$dir/merged2.h" 2>/dev/null; then
        bad family-merge "two new families merged cleanly, so this check cannot see a tail conflict"
    else
        ok "family-merge (two new families do conflict, as the check should see)"
    fi
fi

# ------------------------------------------------------------ id list shape
#
# The host method ids are one macro continuation. A blank line inside it, or a
# line that lost its trailing backslash while a conflict was resolved, ends the
# list at that point: every id below the break disappears, and the error that
# follows names an unrelated id (`M_OS_TMPDIR undeclared`) rather than the line
# that broke. Resolving a conflict in runtime/hostmethods.h is exactly where
# that happens, and it is invisible in review. This runs before anything
# compiles the header, because a broken list is what stops the compile.
if wanted ids; then
    if out=$(awk '
        /^#define TANDEM_HOST_ID_LIST/ { inside = 1; next }
        /^#define TANDEM_HOST_ID_DECL/ { inside = 0; next }
        inside { line[++n] = $0; at[n] = NR }
        END {
            rc = 0
            # Blank lines after the final entry separate the list from the enum
            # and are fine; a blank line before it is a dropped continuation.
            last = 0
            for (i = 1; i <= n; i++)
                if (line[i] !~ /^[ \t]*$/) last = i
            for (i = 1; i <= last; i++) {
                if (line[i] ~ /^[ \t]*$/) {
                    printf "line %d is blank: a continuation was dropped inside the id list\n", at[i]
                    rc = 1
                } else if (i < last && line[i] !~ /\\$/) {
                    printf "line %d does not end in a backslash: a continuation was dropped inside the id list\n", at[i]
                    rc = 1
                }
            }
            if (last < 100) {
                printf "the id list holds %d entries, which is too few to be the whole list\n", last
                rc = 1
            }
            exit rc
        }' "$root/runtime/hostmethods.h" 2>&1); then
        ok ids-continuation
    else
        bad ids-continuation "$(printf '%s' "$out" | tr '\n' '|')"
    fi
fi

# --------------------------------------------------------------- test runner

# `tandem test` is the command users are told to run, and it has to agree with
# the runner CI uses. It did not: a captured stream ends in a newline and the
# directives anchor with `$`, so every `//! stdout: ^x$` case failed against the
# output "x" -- a whole-suite verdict that was wrong in one direction, in favour
# of failure. These two checks keep the two runners together.
if wanted test; then
    if ! "$tandem" test "$work/absent.tdm" 2>&1 | grep -q '^FAIL'; then
        skip_group test "no test command"
    else
        mkdir -p "$work/anchor"
        cat >"$work/anchor/anchored.tdm" <<'TDM'
//! stdout: ^anchored ok$
println("anchored ok");
TDM
        if "$tandem" test "$work/anchor/anchored.tdm" >"$work/anchor.out" 2>&1; then
            ok test-anchored
        else
            bad test-anchored "an anchored directive did not match its own output: $(tr '\n' '|' <"$work/anchor.out")"
        fi

        # The directive is matched line by line, as `grep -E` in tests/run.sh
        # does: an anchor at the end means the end of any line, not only the
        # last one, so the output the case is looking for may be anywhere in it.
        cat >"$work/anchor/multiline.tdm" <<'TDM'
//! stdout: ^second line$
println("first line");
println("second line");
TDM
        if "$tandem" test "$work/anchor/multiline.tdm" >"$work/anchor-multi.out" 2>&1; then
            ok test-anchored-multiline
        else
            bad test-anchored-multiline "an anchored directive did not match the last line of a two-line output: $(tr '\n' '|' <"$work/anchor-multi.out")"
        fi

        # The two entry points are one implementation, and this is the check
        # that keeps it that way: the same named set through `tandem test` and
        # through tests/run.sh has to produce the same per-case verdicts.
        cat >"$work/anchor/passes.tdm" <<'TDM'
//! stdout: ^passes ok$
println("passes ok");
TDM
        cat >"$work/anchor/fails.tdm" <<'TDM'
//! expect: Assertion failed
assert(false, "expected");
TDM
        (
            cd "$root" &&
                "$tandem" test "$work/anchor/passes.tdm" "$work/anchor/fails.tdm" 2>&1 |
                grep -E '^(ok|FAIL)' | awk '{print $1, $2}' | sort
        ) >"$work/via-tandem.txt"
        (
            cd "$root" &&
                ./tests/run.sh "$work/anchor/passes.tdm" "$work/anchor/fails.tdm" 2>&1 |
                grep -E '^(ok|FAIL)' | awk '{print $1, $2}' | sort
        ) >"$work/via-script.txt"
        if [ ! -s "$work/via-tandem.txt" ] || [ ! -s "$work/via-script.txt" ]; then
            bad test-one-implementation "an entry point reported nothing: tandem=[$(tr '\n' '|' <"$work/via-tandem.txt")] script=[$(tr '\n' '|' <"$work/via-script.txt")]"
        elif cmp -s "$work/via-tandem.txt" "$work/via-script.txt"; then
            ok test-one-implementation
        else
            bad test-one-implementation "$(diff -u "$work/via-script.txt" "$work/via-tandem.txt" | tr '\n' '|')"
        fi

        # An anchored directive the program does not satisfy must still fail, so
        # the check above cannot pass by matching nothing.
        cat >"$work/anchor/wrong.tdm" <<'TDM'
//! stdout: ^not what is printed$
println("something else");
TDM
        if "$tandem" test "$work/anchor/wrong.tdm" >"$work/anchor-wrong.out" 2>&1; then
            bad test-anchor-negative "an unsatisfied anchored directive reported a pass"
        else
            ok test-anchor-negative
        fi
    fi
fi

# -------------------------------------------------------------- case count
#
# The number of programs under tests/cases is quoted in README.md and
# MANIFESTO.md, and four crews add cases to this repo, so the quoted number
# drifts low every time somebody forgets it. The tree is the authority here:
# this counts `tests/cases/*.tdm` and holds every "N cases" claim in those two
# documents to that count, naming each place to edit rather than the first.
#
# The count is top-level `tests/cases/*.tdm` only, never recursive: the helpers
# under `tests/cases/lib/` are support files, not cases, which is also how the
# MANIFESTO describes them. A recursive glob would pin the wrong number and make
# the first new helper look like a regression.
#
# The tree count is used and not the number `tests/run.sh` prints at the end,
# because run.sh runs the same glob -- the two are equal by construction. If
# they ever differ, that is a bug in the runner, not something to encode here.
#
# Three ways for this to fail, and only the third is about the number:
#   - the tree holds no cases at all;
#   - a document states an exact count again, which is the shape that drifted;
#   - the tree holds fewer cases than the one documented floor claims.
if wanted case-count; then
    cases=$(case_count)
    exact=$(case_count_exact_places)
    places=$(case_count_floor_places)
    expected=$(case_count_floor_markers_expected)
    found=$(printf '%s' "$places" | grep -c . || true)
    floor=""
    if [ "$cases" -eq 0 ]; then
        bad case-count "found no .tdm files under tests/cases"
    elif [ -n "$exact" ]; then
        bad case-count "an exact count is stored again ($(printf '%s' "$exact" | tr '\n' ' ')) -- the count is derived from the tree; state a floor (\`<!--case-count-floor-->N<!--/case-count-floor-->\`)"
    elif [ "$found" != "$expected" ]; then
        # A marker that disappears takes its check with it, so the number of
        # places is asserted rather than assumed.
        bad case-count "the documents state the suite size in $found places, expected $expected (\`<!--case-count-floor-->N<!--/case-count-floor-->\`)"
    else
        IFS=: read -r doc line floor <<<"$places"
        case "$floor" in
            '' | *[!0-9]*)
                bad case-count "$doc:$line states no number ($floor)"
                ;;
            *)
                if [ "$cases" -lt "$floor" ]; then
                    bad case-count "tests/cases holds $cases programs, fewer than the $floor $doc:$line claims"
                else
                    ok "case-count ($cases cases, documented floor $floor)"
                fi
                ;;
        esac
    fi
fi

# ---------------------------------------------------- case-number uniqueness
#
# A case is identified by its suite and its number -- `cases/952`, never the
# filename alone -- so two files sharing a number make every later reference to
# that case ambiguous while the filenames stay distinct and nothing fails. The
# count check cannot see it: two files are still two programs. It happened three
# times in one night (twice at 952, once at 953) before anyone noticed, so the
# numbers get a check of their own.
#
# On a collision the message names every file in the group and prints the next
# free number, because the person who hits this needs that number immediately
# and working it out by hand is what cost the round trips this check prevents.
# The same rule applies to every suite, not just the case files: a number
# identifies a case within its suite, so the differential block, the negative
# tests and the leak programs each have their own sequence, and the same number
# in two suites is not a collision. Two 938s did sit in the differential block
# past a green run of this check while it only looked at tests/cases.
#
# case_numbers_duplicates DIR prints one line per collision, naming the suite,
# the number and every file in it. DIR holds suites as its subdirectories, which
# is `tests` for the real tree and a fixture directory for the control below.
# A case is its stem: `938-uri-encoding.tdm` and `938-uri-encoding.js` are one
# case in two files, and so are `900-name.tdm` and `900-name.ok.tdm`. A number
# held by two different stems is the collision.
case_numbers_duplicates() {
    local dir=$1 suite stems n count names
    for suite in "$dir"/*/; do
        [ -d "$suite" ] || continue
        stems=$(ls "$suite" 2>/dev/null | sed -n 's/^\([0-9][0-9]*\)-\(.*\)$/\1 \2/p' |
                sed 's/\..*$//' | sort -u)
        [ -n "$stems" ] || continue
        for n in $(printf '%s\n' "$stems" | sed 's/ .*//' | sort | uniq -d); do
            count=$(printf '%s\n' "$stems" | grep -c "^$n ")
            names=$(ls "$suite$n"-* 2>/dev/null | sed 's|.*/||' | tr '\n' ' ')
            highest=$(printf '%s\n' "$stems" | sed 's/ .*//' | sort -n | tail -1)
            free=$(printf '%03d' $((10#$highest + 1)))
            printf '%s: %s names %s cases (%s). Next free in %s: %s\n' \
                   "$(basename "$suite")" "$n" "$count" "${names% }" \
                   "$(basename "$suite")" "$free"
        done
    done
}

if wanted case-numbers; then
    collisions=$(case_numbers_duplicates "$root/tests")
    if [ -n "$collisions" ]; then
        msg=$(printf '%s' "$collisions" | tr '\n' '; ' | sed 's/; $//')
        bad case-numbers "$msg"
    else
        total=0
        for suite in "$root"/tests/*/; do
            [ -d "$suite" ] || continue
            n=$(ls "$suite" 2>/dev/null | sed -n 's/^\([0-9][0-9]*\)-.*/\1/p' |
                grep -c .)
            total=$((total + n))
        done
        ok "case-numbers ($total distinct across $(ls -d "$root"/tests/*/ | \
            wc -l | tr -d ' ') directories)"
    fi
fi

# The control: the check has to fail on a fixture that holds two files with one
# number, and pass once one of them is renumbered. The fixture mirrors the pair
# that got past the old check -- two 938s in the differential block -- and lives
# outside every real suite, so nothing here can turn the tree red.
if wanted case-numbers-control; then
    fixture=$root/tests/tooling/fixtures/case-numbers-938-uri-encoding
    found=$(case_numbers_duplicates "$fixture")
    if [ -z "$found" ]; then
        bad case-numbers-control "the fixture's duplicate was not seen"
    elif ! printf '%s' "$found" | grep -q 'differential: 938 names 2'; then
        bad case-numbers-control "the message does not name the suite: $found"
    else
        ok "case-numbers-control (a duplicate in the fixture is named with its suite)"
        copy=$work/case-numbers-copy
        cp -r "$fixture" "$copy"
        mv "$copy/differential/938-uri-encoding.tdm" \
           "$copy/differential/947-uri-encoding.tdm"
        if [ -n "$(case_numbers_duplicates "$copy")" ]; then
            bad case-numbers-control "a renumbered fixture still reports a collision"
        else
            ok "case-numbers-control (renumbering one clears it)"
        fi
    fi
fi

# ------------------------------------------------------- the count claim
#
# The documents make one claim about the suite's size, and this runs the check
# against a sandbox tree four ways: the claim broken, the claim absent, the shape
# that used to drift reintroduced, and the claim honest. Without the fourth, a
# check that fails on everything would pass all three of the others.
if wanted case-count-claim; then
    sandbox=$work/count-claim
    cases=$(case_count)
    floor_ok=$((cases - 7))
    floor_high=$((cases + 7))

    # claim_doc FLOOR [EXACT]: a sandbox whose MANIFESTO states FLOOR, and whose
    # README states an old exact count too when EXACT is given.
    claim_doc() {
        rm -rf "$sandbox"
        mkdir -p "$sandbox/tests" "$sandbox/bin"
        ln -s "$root/tests/cases" "$sandbox/tests/cases"
        ln -s "$tandem" "$sandbox/bin/tandem"
        cp "$here/tooling.sh" "$sandbox/tests/tooling.sh"
        printf 'make test        # the case suite, then the tooling checks\n' >"$sandbox/README.md"
        [ -n "${2:-}" ] && printf '\nThe suite is <!--case-count-->%s<!--/case-count--> cases.\n' "$2" >>"$sandbox/README.md"
        {
            printf '5. **A body of evidence.** More than '
            [ -n "$1" ] && printf '<!--case-count-floor-->%s<!--/case-count-floor-->' "$1"
            printf ' test cases, 14 examples\n'
        } >"$sandbox/MANIFESTO.md"
    }

    # A leftover exact marker is a failure whatever the floor says.
    claim_doc "$floor_ok" $((cases - 3))
    if docs=$(bash "$sandbox/tests/tooling.sh" --check-case-count 2>&1); then
        bad case-count-claim "an exact count passed the check: $docs"
    elif ! printf '%s' "$docs" | grep -q 'exact count is stored again'; then
        bad case-count-claim "the check did not name the exact marker: $docs"
    # A floor the tree cannot meet is a failure, and the message names both.
    else
        claim_doc "$floor_high"
        if docs=$(bash "$sandbox/tests/tooling.sh" --check-case-count 2>&1); then
            bad case-count-claim "a floor above the tree passed: $docs"
        elif ! printf '%s' "$docs" | grep -q "fewer than the $floor_high"; then
            bad case-count-claim "the message did not name the claim: $docs"
        # A document with no claim at all is a failure: the check cannot silently
        # have nothing to check.
        else
            claim_doc ""
            if docs=$(bash "$sandbox/tests/tooling.sh" --check-case-count 2>&1); then
                bad case-count-claim "a document with no claim passed: $docs"
            elif ! printf '%s' "$docs" | grep -q 'state the suite size in 0 places'; then
                bad case-count-claim "the message did not name the missing claim: $docs"
            # And an honest floor passes, so the three failures above mean
            # something.
            else
                claim_doc "$floor_ok"
                if ! out=$(bash "$sandbox/tests/tooling.sh" --check-case-count 2>&1); then
                    bad case-count-claim "an honest floor failed: $out"
                elif ! printf '%s' "$out" | grep -q "documented floor $floor_ok"; then
                    bad case-count-claim "the honest run reported no floor: $out"
                else
                    ok case-count-claim
                fi
            fi
        fi
    fi
fi

# --------------------------------------------------- the count flags answer
#
# `--case-count` and `--check-case-count` are modes of this script, not names of
# groups. For their whole life the unknown-group guard ran before their dispatch,
# so the check answered `no check group matches "--check-case-count"` and exited
# 2, and every drift was repaired by hand while the command that exists to report
# it said it did not exist. The dispatch now sits above the guard.
#
# What is left to hold is the pair of properties that conflict: the flags answer
# at all, and a name that really is unknown still exits 2 rather than running a
# zero-check tally that reads like a pass. Exit 0 and exit 1 are both answers
# from a working flag -- 1 is "the documents disagree with the tree", which is
# the count gate's business, not this group's.
if wanted case-count-flags; then
    "$here/tooling.sh" --check-case-count >"$work/count-check.out" 2>&1
    rc=$?
    if grep -q 'no check group matches' "$work/count-check.out"; then
        bad case-count-flags "--check-case-count answered with the guard's message: $(tr '\n' ' ' <"$work/count-check.out")"
    elif [ "$rc" != 0 ] && [ "$rc" != 1 ]; then
        bad case-count-flags "--check-case-count exited $rc: neither 0 (agrees) nor 1 (disagrees)"
    elif ! grep -q 'case-count: ' "$work/count-check.out"; then
        bad case-count-flags "--check-case-count printed no count line: $(tr '\n' ' ' <"$work/count-check.out")"
    else
        ok "case-count-flags (--check-case-count answers instead of the guard)"
    fi

    "$here/tooling.sh" --case-count >"$work/count-print.out" 2>&1
    rc=$?
    if [ "$rc" != 0 ] || ! grep -qx "case-count: tests/cases holds $(case_count) files" "$work/count-print.out"; then
        bad case-count-flags "--case-count did not print the tree number (exit $rc): $(tr '\n' ' ' <"$work/count-print.out")"
    else
        ok "case-count-flags (--case-count prints the number the tree holds)"
    fi

    "$here/tooling.sh" --not-a-group >"$work/guard.err" 2>&1
    rc=$?
    if [ "$rc" = 2 ] && grep -q 'no check group matches' "$work/guard.err"; then
        ok "case-count-flags (an unknown group still exits 2)"
    else
        bad case-count-flags "an unknown group exited $rc: $(tr '\n' ' ' <"$work/guard.err")"
    fi
fi

# ------------------------------------------------------ `tandem update`
#
# `update` is the one command that writes over the install it is running from,
# so the checks are on what it refuses and what it leaves behind: a checksum
# that does not describe the archive installs nothing, an interrupted swap is
# repaired by the next run, and a compiler a package manager owns is not touched.
#
# The release site is a directory laid out like GitHub's, handed to the command
# through TANDEM_UPDATE_SITE, so the whole download, hash and swap path runs
# with no network. What a real release adds on top is the tarball's contents,
# which these cases make as small as they can be.
# ---------------------------------------------------------- new webapp
#
# `tandem new webapp <dir>` writes a project that builds against std/web/app
# through a relative import. The generated tree is checked with the compiler
# that wrote it, and a non-empty target is refused instead of overwritten.
if wanted new; then
    if out=$("$tandem" new webapp -h 2>&1) && printf '%s' "$out" | grep -q 'Usage: tandem new webapp <dir>'; then
        ok "new (webapp usage)"
    else
        bad "new (webapp usage)" "expected the webapp usage, got: $(printf '%s' "$out" | tr '\n' ' ')"
    fi

    if out=$("$tandem" new webapp "$work/scaffold" --std "$root/std" 2>&1) &&
        [ -f "$work/scaffold/app.tdm" ] &&
        [ -f "$work/scaffold/views/layout.html" ] &&
        [ -f "$work/scaffold/views/home.html" ] &&
        [ -f "$work/scaffold/public/style.css" ] &&
        [ -f "$work/scaffold/README.md" ] &&
        printf '%s' "$out" | grep -q 'tandem new webapp: wrote a working app'; then
        ok "new (writes the webapp tree)"
    else
        bad "new (writes the webapp tree)" "expected app.tdm, views, public and README, got: $(printf '%s' "$out" | tr '\n' ' ')"
    fi

    if out=$("$tandem" check "$work/scaffold/app.tdm" 2>&1); then
        ok "new (generated app typechecks)"
    else
        bad "new (generated app typechecks)" "$(printf '%s' "$out" | tr '\n' ' ')"
    fi

    if grep -q 'middleware.requestLogger()' "$work/scaffold/app.tdm" &&
        grep -q 'middleware.cors(' "$work/scaffold/app.tdm" &&
        grep -q 'middleware.bodyLimit(' "$work/scaffold/app.tdm"; then
        ok "new (generated app wires the middleware chain)"
    else
        bad "new (generated app wires the middleware chain)" "expected requestLogger, cors and bodyLimit in $work/scaffold/app.tdm"
    fi

    if out=$("$tandem" new webapp "$work/scaffold" --std "$root/std" 2>&1); then rc=0; else rc=$?; fi
    if [ "$rc" != 0 ] && printf '%s' "$out" | grep -q 'is not empty'; then
        ok "new (refuses a non-empty target)"
    else
        bad "new (refuses a non-empty target)" "exit $rc: $(printf '%s' "$out" | tr '\n' ' ')"
    fi

    if out=$("$tandem" new nope "$work/nope" 2>&1); then rc=0; else rc=$?; fi
    if [ "$rc" != 0 ] && printf '%s' "$out" | grep -q "unknown template 'nope'"; then
        ok "new (refuses an unknown template)"
    else
        bad "new (refuses an unknown template)" "exit $rc: $(printf '%s' "$out" | tr '\n' ' ')"
    fi
fi

if wanted update; then
    case "$(uname -s)/$(uname -m)" in
        Linux/x86_64) release_target=linux-x86_64 ;;
        Darwin/arm64) release_target=macos-arm64 ;;
        Darwin/x86_64) release_target=macos-x86_64 ;;
        *) release_target= ;;
    esac

    sha_of() {
        if command -v sha256sum >/dev/null 2>&1; then
            sha256sum "$1" | cut -d' ' -f1
        else
            shasum -a 256 "$1" | cut -d' ' -f1
        fi
    }

    # <site> <version> [tamper]: a release site with one archive, checksums over
    # the archive, and the version `latest` names.
    make_site() {
        site=$1 ver=$2 tamper=${3:-}
        rm -rf "$site"
        mkdir -p "$site/releases/download/v$ver"
        printf '%s\n' "$ver" >"$site/latest"
        stage="$work/release-$ver"
        rm -rf "$stage"
        mkdir -p "$stage/bin" "$stage/runtime"
        cat >"$stage/bin/tandem" <<SH
#!/bin/sh
case "\$1" in
    version|--version) echo "tandem $ver" ;;
    *) exit 0 ;;
esac
SH
        chmod 755 "$stage/bin/tandem"
        printf '// runtime sources for %s\n' "$ver" >"$stage/runtime/version.h"
        tar -czf "$site/releases/download/v$ver/tandem-$ver-$release_target.tar.gz" \
            -C "$stage" bin runtime
        (
            cd "$site/releases/download/v$ver" || exit 1
            sha256sum ./*.tar.gz >SHA256SUMS
        )
        if [ -n "$tamper" ]; then
            # What a proxy that swapped the archive produces: a checksum that
            # describes something else.
            printf '%064d  tandem-%s-%s.tar.gz\n' 0 "$ver" "$release_target" \
                >"$site/releases/download/v$ver/SHA256SUMS"
        fi
    }

    # <prefix>: an install the way install.sh writes one, using this build as
    # the installed compiler so the versions it reports are the tree's own.
    # `installed_runtime` is the runtime's own copy of that version, which a
    # rollback has to put back unchanged.
    make_prefix() {
        p=$1
        rm -rf "$p"
        mkdir -p "$p/lib/tandem" "$p/bin"
        cp "$tandem" "$p/lib/tandem/tandem"
        cp -R "$root/runtime" "$p/lib/tandem/runtime"
        installed=$("$p/lib/tandem/tandem" version)
        installed=${installed#tandem }
        installed_runtime=$(sha_of "$p/lib/tandem/runtime/core.c")
    }

    if [ -z "$release_target" ]; then
        skip_group update "no release is built for $(uname -s) $(uname -m)"
    else
        site=$work/site
        prefix=$work/prefix
        make_prefix "$prefix"
        compiler=$prefix/lib/tandem/tandem

        # --check answers "is this install current" with a status a script reads.
        make_site "$site" "$installed"
        out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_SITE="file://$site" "$compiler" update --check 2>&1)
        rc=$?
        if [ "$rc" = 0 ] && printf '%s' "$out" | grep -q "up to date"; then
            ok "update (--check on the current release exits 0)"
        else
            bad update "--check on the current release exited $rc: $out"
        fi

        newer=99.0.0
        make_site "$site" "$newer"
        out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_SITE="file://$site" "$compiler" update --check 2>&1)
        rc=$?
        if [ "$rc" != 1 ]; then
            bad update "--check with a newer release exited $rc, expected 1: $out"
        elif ! printf '%s' "$out" | grep -qF "latest        $newer"; then
            bad update "--check did not name both versions: $out"
        elif ! printf '%s' "$out" | grep -qF "installed     $installed"; then
            bad update "--check did not name both versions: $out"
        else
            ok "update (--check names both versions and exits 1 when they differ)"
        fi

        # A site that is not there is an offline box, not a crash and not a hang.
        out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_SITE="file://$work/no-such-site" "$compiler" update --check 2>&1)
        rc=$?
        if [ "$rc" != 2 ]; then
            bad update "an unreachable site exited $rc, expected 2: $out"
        elif ! printf '%s' "$out" | grep -q "cannot ask"; then
            bad update "an unreachable site did not say what it could not ask: $out"
        elif printf '%s' "$out" | grep -qi 'segmentation\|abort\|panic'; then
            bad update "an unreachable site crashed: $out"
        else
            ok "update (an unreachable site says so, exit 2, no crash)"
        fi

        # --dry-run writes nothing at all.
        out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_SITE="file://$site" "$compiler" update --dry-run 2>&1)
        rc=$?
        if [ "$rc" != 0 ]; then
            bad update "--dry-run exited $rc: $out"
        elif ! printf '%s' "$out" | grep -q "dry run: nothing downloaded"; then
            bad update "--dry-run did not say it wrote nothing: $out"
        elif [ -e "$prefix/lib/tandem/tandem.old" ] || [ -e "$prefix/lib/tandem/.update-journal" ]; then
            bad update "--dry-run left files in the install directory"
        elif [ "$("$compiler" version)" != "tandem $installed" ]; then
            bad update "--dry-run changed the installed compiler"
        else
            ok "update (--dry-run prints the plan and writes nothing)"
        fi

        # A checksum that does not describe the archive installs nothing.
        make_site "$work/site-tampered" 98.0.0 tamper
        out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_SITE="file://$work/site-tampered" "$compiler" update 2>&1)
        rc=$?
        if [ "$rc" = 0 ]; then
            bad update "a tampered archive was installed (exit 0): $out"
        elif ! printf '%s' "$out" | grep -q "SHA256SUMS says"; then
            bad update "a tampered archive was refused without naming the checksum: $out"
        elif [ "$("$compiler" version)" != "tandem $installed" ]; then
            bad update "a refused update changed the installed compiler"
        elif [ -e "$prefix/lib/tandem/tandem.old" ]; then
            bad update "a refused update left a .old compiler behind"
        elif printf '%s' "$out" | grep -qi 'segmentation\|abort'; then
            bad update "a tampered archive crashed the command: $out"
        else
            ok "update (a tampered checksum installs nothing and leaves the old compiler)"
        fi

        # A good release lands, keeps the previous compiler, and answers with the
        # new version.
        good=97.0.0
        make_site "$site" "$good"
        out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_SITE="file://$site" "$compiler" update 2>&1)
        rc=$?
        if [ "$rc" != 0 ]; then
            bad update "a verified release exited $rc: $out"
        elif [ "$("$compiler" version 2>&1)" != "tandem $good" ]; then
            bad update "after the update the compiler answers $("$compiler" version 2>&1), expected tandem $good"
        elif [ ! -x "$prefix/lib/tandem/tandem.old" ]; then
            bad update "the previous compiler was not kept at tandem.old"
        elif [ "$("$prefix/lib/tandem/tandem.old" version 2>&1)" != "tandem $installed" ]; then
            bad update "tandem.old is $("$prefix/lib/tandem/tandem.old" version 2>&1), expected the previous $installed"
        else
            ok "update (a verified release installs and keeps the previous compiler)"
        fi

        # An update that dies between the two renames is repaired by the next
        # run, and until then the previous compiler still answers.
        make_prefix "$prefix"
        compiler=$prefix/lib/tandem/tandem
        make_site "$site" 96.0.0
        out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_FAULT=mid-swap TANDEM_UPDATE_SITE="file://$site" "$compiler" update 2>&1)
        rc=$?
        if [ "$rc" != 137 ]; then
            bad update "the mid-swap fault exited $rc, expected 137: $out"
        elif [ ! -e "$prefix/lib/tandem/.update-journal" ]; then
            bad update "an interrupted update left no journal to repair from"
        elif [ "$("$compiler" version 2>&1)" != "tandem $installed" ]; then
            bad update "an interrupted update left an unusable compiler: $("$compiler" version 2>&1)"
        else
            out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_SITE="file://$site" "$compiler" update --dry-run 2>&1)
            if ! printf '%s' "$out" | grep -q "repaired an interrupted update"; then
                bad update "the next run did not repair the interrupted update: $out"
            elif [ -e "$prefix/lib/tandem/.update-journal" ]; then
                bad update "the repair left the journal behind"
            elif [ "$(sha_of "$prefix/lib/tandem/runtime/core.c")" != "$installed_runtime" ]; then
                bad update "the repair did not put the previous runtime back"
            elif [ "$("$compiler" version 2>&1)" != "tandem $installed" ]; then
                bad update "after the repair the compiler answers $("$compiler" version 2>&1)"
            else
                ok "update (an update interrupted mid-swap is repaired and the old compiler works)"
            fi
        fi

        # A compiler a package manager owns is refused, with the command that
        # owns it named.
        out=$(env -u APPIMAGE APPDIR="$prefix" TANDEM_UPDATE_SITE="file://$site" \
            "$compiler" update 2>&1)
        rc=$?
        if [ "$rc" = 0 ]; then
            bad update "an AppImage install updated itself (exit 0): $out"
        elif ! printf '%s' "$out" | grep -q "AppImage"; then
            bad update "the refusal for an AppImage did not name the AppImage: $out"
        else
            ok "update (a package-managed install is refused with its own command named)"
        fi

        # A release name that is not one never reaches a URL.
        out=$(env -u APPIMAGE -u APPDIR TANDEM_UPDATE_SITE="file://$site" \
            "$compiler" update --version 'x; rm -rf /' 2>&1)
        rc=$?
        if [ "$rc" = 0 ] || ! printf '%s' "$out" | grep -q "is not a release name"; then
            bad update "an unusable --version was not refused: $out"
        else
            ok "update (--version refuses a name that is not a release)"
        fi
    fi
fi

# ------------------------------------------------------------------- zed
#
# The Zed project tasks: .zed/tasks.json is what a person picks from the
# `task: spawn` action when the checkout is open in Zed. tests/zed-tasks.mjs
# checks the file against the tree (the fields and enum values Zed accepts,
# every $ZED_* variable, every make target, every compiler subcommand, the
# current-file tasks saving first, and every label documented in docs/zed.md),
# and the commands the file tasks run are exercised here on a temporary
# program so a task that names a flag the compiler does not have fails.

if wanted zed; then
    if ! command -v node >/dev/null 2>&1; then
        skip_group zed "no node here (tests/differential needs one too)"
    else
        if out=$(node "$root/tests/zed-tasks.mjs" "$root" 2>&1); then
            ok zed-tasks
            printf '      %s\n' "$out"
        else
            bad zed-tasks "$(printf '%s' "$out" | tr '\n' '|')"
        fi
    fi

    cat > "$work/zed-sample.tdm" <<'TDM'
println("zed");
TDM

    if out=$("$tandem" check "$work/zed-sample.tdm" 2>&1); then
        ok "zed (check current file)"
    else
        bad "zed (check current file)" "$(printf '%s' "$out" | tr '\n' ' ')"
    fi

    if out=$("$tandem" fmt --check "$work/zed-sample.tdm" 2>&1); then
        ok "zed (format current file: the sample is already canonical)"
    else
        bad "zed (format current file)" "$(printf '%s' "$out" | tr '\n' ' ')"
    fi

    printf 'println( "zed" );\n' > "$work/zed-unformatted.tdm"
    if out=$("$tandem" fmt "$work/zed-unformatted.tdm" 2>&1) &&
        cmp -s "$work/zed-unformatted.tdm" "$work/zed-sample.tdm"; then
        ok "zed (format current file rewrites to the canonical layout)"
    else
        bad "zed (format current file rewrites)" "$(printf '%s' "$out" | tr '\n' ' ')"
    fi

    if out=$("$tandem" lint "$work/zed-sample.tdm" 2>&1); then
        ok "zed (lint current file)"
    else
        bad "zed (lint current file)" "$(printf '%s' "$out" | tr '\n' ' ')"
    fi

    if out=$("$tandem" run "$work/zed-sample.tdm" 2>&1) && [ "$out" = "zed" ]; then
        ok "zed (run current file)"
    else
        bad "zed (run current file)" "expected zed, got: $(printf '%s' "$out" | tr '\n' ' ')"
    fi

    if out=$("$tandem" build "$work/zed-sample.tdm" -o "$work/zed-sample" 2>&1) &&
        [ -x "$work/zed-sample" ] && [ "$("$work/zed-sample" 2>&1)" = "zed" ]; then
        ok "zed (build current file)"
    else
        bad "zed (build current file)" "$(printf '%s' "$out" | tr '\n' ' ')"
    fi
fi

# ---------------------------------------------------------------- x64 asm
#
# The x86-64 instruction encoder (compiler/x64asm.c). Its listing of the bytes
# it encoded must be exactly what GNU objdump prints for those same bytes, and
# decoding them back to AT&T assembly and assembling that again must reproduce
# the bytes. The refusals are checked by name so a wrong operand fails long
# before the bytes it could have produced are written.
if wanted x64; then
    x64_dir="$work/x64"
    mkdir -p "$x64_dir"
    x64_fixture="$here/tooling/fixtures/x64-listing.s"

    if "$tandem" asm --assemble "$x64_fixture" -o "$x64_dir/bytes.bin" \
            >"$x64_dir/ours.lst" 2>"$x64_dir/assemble.err"; then
        ok "x64 (assemble the fixture to bytes and a listing)"
    else
        bad "x64 (assemble the fixture to bytes and a listing)" \
            "$(tr '\n' '|' <"$x64_dir/assemble.err")"
    fi

    if [ -s "$x64_dir/bytes.bin" ]; then
        ok "x64 (the assembler wrote bytes)"
    else
        bad "x64 (the assembler wrote bytes)" "bytes.bin is missing or empty"
    fi

    if command -v objdump >/dev/null 2>&1; then
        objdump -D -b binary -m i386:x86-64 "$x64_dir/bytes.bin" 2>"$x64_dir/objdump.err" |
            sed -n '/^ *[0-9a-f][0-9a-f]*:	/p' >"$x64_dir/objdump.lst"
        if cmp -s "$x64_dir/ours.lst" "$x64_dir/objdump.lst"; then
            ok "x64 (the listing matches objdump on the same bytes)"
        else
            bad "x64 (the listing matches objdump on the same bytes)" \
                "$(diff -u "$x64_dir/objdump.lst" "$x64_dir/ours.lst" | head -20 | tr '\n' '|')"
        fi
    else
        skip_group x64-objdump "needs objdump"
    fi

    if "$tandem" asm --disassemble "$x64_dir/bytes.bin" >"$x64_dir/round.s" 2>"$x64_dir/round.err" &&
       "$tandem" asm --assemble "$x64_dir/round.s" -o "$x64_dir/round.bin" \
            >"$x64_dir/round.lst" 2>>"$x64_dir/round.err" &&
       cmp -s "$x64_dir/bytes.bin" "$x64_dir/round.bin" &&
       cmp -s "$x64_dir/ours.lst" "$x64_dir/round.lst"; then
        ok "x64 (decode and reassemble round-trips the bytes and the listing)"
    else
        bad "x64 (decode and reassemble round-trips the bytes and the listing)" \
            "$(tr '\n' '|' <"$x64_dir/round.err")"
    fi

    # Each refusal must fail and name the offending operand, not a bare parse
    # error. `check_x64_refusal NAME INPUT EXPECTED`.
    check_x64_refusal() {
        local name=$1 source=$2 expected=$3
        printf '%s\n' "$source" >"$x64_dir/bad.s"
        if out=$("$tandem" asm --assemble "$x64_dir/bad.s" 2>&1); then
            bad "x64 refuses $name" "accepted: $source"
        elif printf '%s' "$out" | grep -qF -- "$expected"; then
            ok "x64 refuses $name"
        else
            bad "x64 refuses $name" "expected '$expected', got: $(printf '%s' "$out" | tr '\n' '|')"
        fi
    }

    check_x64_refusal "a width mismatch" "movq %eax, %rax" "no encoding"
    check_x64_refusal "an immediate that cannot fit" "movb \$511, %al" "no encoding"
    check_x64_refusal "rsp as an index" "movq 8(%rax,%rsp,4), %rbx" "rsp cannot be an index register"
    check_x64_refusal "a missing label" "jmp nowhere" "undefined label 'nowhere'"
    check_x64_refusal "an unsized memory operand" "dec (%rax)" "needs a size suffix"
    check_x64_refusal "an unknown mnemonic" "frobnicate %rax" "unknown mnemonic"
    check_x64_refusal "an unknown register" "mov %r99, %rax" "unknown register"
fi

# ------------------------------------------------------- own IR printing
#
# `tandem ir` prints the own IR for a core-tier program (docs/without-llvm.md
# section 1): a whole module, not LLVM text, for every core program. The LLVM
# text stays for the std/alloc tiers until the own backend replaces it.
if wanted own-ir; then
    irwork="$work/own-ir"
    mkdir -p "$irwork"
    cat > "$irwork/core.tdm" <<'TDM'
#![no_std]
const salt: i64 = 3;
fn add(a: i64, b: i64): i64 { return a + b * salt; }
fn main(): i64 {
  let sum = 0;
  for (let i = 0; i < 5; i++) {
    if (i % 2 == 0) { sum = add(sum, i); } else { sum += i; }
  }
  return sum;
}
TDM
    if "$tandem" ir "$irwork/core.tdm" > "$irwork/core.ir" 2> "$irwork/core.err" &&
        [ -s "$irwork/core.ir" ]; then
        if grep -q '^module' "$irwork/core.ir" &&
            grep -q '@t_fn_' "$irwork/core.ir" &&
            grep -q 'add i64' "$irwork/core.ir" &&
            grep -q 'condbr' "$irwork/core.ir" &&
            grep -q '@main' "$irwork/core.ir" &&
            grep -q 'ret i64' "$irwork/core.ir"; then
            ok "own-ir (core program prints a whole module)"
        else
            bad "own-ir (core program prints a whole module)" "missing expected IR: $(head -3 "$irwork/core.ir" | tr '\n' '|')"
        fi
        if grep -q 'target triple' "$irwork/core.ir"; then
            bad "own-ir (not LLVM text)" "the output is still LLVM IR"
        else
            ok "own-ir (not LLVM text)"
        fi
    else
        bad "own-ir (core program prints a whole module)" "$(tr '\n' '|' < "$irwork/core.err")"
    fi

    cat > "$irwork/io.tdm" <<'TDM'
#![no_std]
fn main(): i64 {
  const first: i64 = readByte();
  if (first != 97) return 1;
  return writeByte(first);
}
TDM
    if "$tandem" ir "$irwork/io.tdm" > "$irwork/io.ir" 2> "$irwork/io.err" &&
        grep -q 't_core_read_byte' "$irwork/io.ir" &&
        grep -q 't_core_write_byte' "$irwork/io.ir"; then
        ok "own-ir (readByte/writeByte lower to declared externs)"
    else
        bad "own-ir (readByte/writeByte lower to declared externs)" "$(tr '\n' '|' < "$irwork/io.err")"
    fi

    cat > "$irwork/f64.tdm" <<'TDM'
#![no_std]
fn half(x: f64): f64 { return x / 2.0; }
fn main(): i64 {
  let r: f64 = half(5.0);
  if (r > 2.0) return 1;
  return 0;
}
TDM
    if "$tandem" ir "$irwork/f64.tdm" > "$irwork/f64.ir" 2> "$irwork/f64.err" &&
        grep -q 'fdiv f64' "$irwork/f64.ir" &&
        grep -q 'fcmp ogt' "$irwork/f64.ir"; then
        ok "own-ir (f64 arithmetic and comparison)"
    else
        bad "own-ir (f64 arithmetic and comparison)" "$(tr '\n' '|' < "$irwork/f64.err")"
    fi

    if "$tandem" ir "$root/examples/01-hello.tdm" > "$irwork/std.ir" 2> "$irwork/std.err" &&
        grep -q 'target triple' "$irwork/std.ir"; then
        ok "own-ir (a std-tier program still prints LLVM IR until S4)"
    else
        bad "own-ir (a std-tier program still prints LLVM IR until S4)" "$(tr '\n' '|' < "$irwork/std.err")"
    fi

    cat > "$irwork/inline.tdm" <<'TDM'
#![no_std]
fn inc(x: i64): i64 { return x + 1; }
fn main(): i64 { return inc(41); }
TDM
    if "$tandem" ir "$irwork/inline.tdm" > "$irwork/inline.ir" 2> "$irwork/inline.err" &&
        ! grep -q 'call @t_fn_1' "$irwork/inline.ir" &&
        grep -q 'inl_cont' "$irwork/inline.ir" &&
        grep -q 'add i64' "$irwork/inline.ir"; then
        ok "own-ir (leaf inline removes the call from the caller)"
    else
        bad "own-ir (leaf inline removes the call from the caller)" "$(tr '\n' '|' < "$irwork/inline.err")"
    fi
    if TANDEM_OPT_INLINE=0 "$tandem" ir "$irwork/inline.tdm" > "$irwork/inline-off.ir" 2> "$irwork/inline-off.err" &&
        grep -q 'call @t_fn_1' "$irwork/inline-off.ir"; then
        ok "own-ir (TANDEM_OPT_INLINE=0 leaves the call)"
    else
        bad "own-ir (TANDEM_OPT_INLINE=0 leaves the call)" "$(tr '\n' '|' < "$irwork/inline-off.err")"
    fi
fi

# ---------------------------------------------------------------- backend
#
# The backend switch: TANDEM_BACKEND and --backend choose the code generator;
# LLVM stays the default and an unknown name is refused by name instead of
# falling back to it. Whether the own backend builds and runs programs is the
# own suites' question (tests/x64-backend.sh, tests/own-suite.sh); this group
# proves the switch itself reaches the own code generator, which already writes
# `\t.file "<tandem-own>"` into the assembly it keeps.
if wanted backend; then
    printf 'println("backend");\n' >"$work/backend.tdm"

    for form in "--backend bogus" "--backend=bogus"; do
        # shellcheck disable=SC2086
        if out=$("$tandem" build $form "$work/backend.tdm" -o "$work/bogus" 2>&1); then
            bad "backend ($form is refused)" "the build succeeded"
        elif printf '%s' "$out" | grep -q "unknown backend"; then
            ok "backend ($form is refused by name)"
        else
            bad "backend ($form is refused by name)" "got: $(printf '%s' "$out" | tr '\n' ' ')"
        fi
    done

    if out=$(TANDEM_BACKEND=bogus "$tandem" build "$work/backend.tdm" -o "$work/bogus" 2>&1); then
        bad "backend (TANDEM_BACKEND=bogus is refused)" "the build succeeded"
    elif printf '%s' "$out" | grep -q "unknown TANDEM_BACKEND"; then
        ok "backend (TANDEM_BACKEND=bogus is refused by name)"
    else
        bad "backend (TANDEM_BACKEND=bogus is refused by name)" "got: $(printf '%s' "$out" | tr '\n' ' ')"
    fi

    XDG_CACHE_HOME="$work/cache" TANDEM_BACKEND=own "$tandem" build --keep "$work/backend.tdm" \
        -o "$work/own" >"$work/own-build.log" 2>&1
    if [ -f "$work/own.s" ] && grep -q '<tandem-own>' "$work/own.s" && [ ! -e "$work/own.ll" ]; then
        ok "backend (TANDEM_BACKEND=own reaches the own code generator)"
    else
        bad "backend (TANDEM_BACKEND=own reaches the own code generator)" \
            "files: $(ls "$work/own"* 2>/dev/null | tr '\n' ' '); $(tail -2 "$work/own-build.log" | tr '\n' ' ')"
    fi

    "$tandem" build --backend=own --keep "$work/backend.tdm" -o "$work/own2" >"$work/own2-build.log" 2>&1
    if [ -f "$work/own2.s" ] && grep -q '<tandem-own>' "$work/own2.s" && [ ! -e "$work/own2.ll" ]; then
        ok "backend (--backend=own reaches the own code generator)"
    else
        bad "backend (--backend=own reaches the own code generator)" \
            "files: $(ls "$work/own2"* 2>/dev/null | tr '\n' ' '); $(tail -2 "$work/own2-build.log" | tr '\n' ' ')"
    fi

    "$tandem" build --keep "$work/backend.tdm" -o "$work/def" >"$work/def-build.log" 2>&1
    if [ -x "$work/def" ] && [ ! -e "$work/def.s" ]; then
        ok "backend (the default stays LLVM)"
    else
        bad "backend (the default stays LLVM)" \
            "files: $(ls "$work/def"* 2>/dev/null | tr '\n' ' '); $(tail -2 "$work/def-build.log" | tr '\n' ' ')"
    fi
fi

# ------------------------------------------------------- counter narrowing
#
# An i64 induction variable whose proven range fits signed 32 bits runs as
# i32 in the own backend: the emitted core loop must use 32-bit increments and
# comparisons, and leave a range that does not fit at 64 bits.
if wanted narrow; then
    cat >"$work/narrow.tdm" <<'TDM'
#![no_std]
fn main(): i64 {
  let s: i64 = 0;
  for (let i: i64 = 0; i < 100; i++) {
    s = s + i;
  }
  if (s == 4950) { return 0; }
  return 1;
}
TDM
    cat >"$work/wide.tdm" <<'TDM'
#![no_std]
fn main(): i64 {
  let s: i64 = 0;
  let i: i64 = 0;
  while (i < 3000000000) {
    if (i == 0) { return 0; }
    s = s + i;
    i = i + 1;
  }
  return 1;
}
TDM
    if "$tandem" build --backend=own --no-std -O3 --keep "$work/narrow.tdm" \
        -o "$work/narrow" >"$work/narrow.log" 2>&1; then
        if "$work/narrow"; then
            ok "narrow (the narrowed core loop runs)"
        else
            bad "narrow (the narrowed core loop runs)" "exit status $?"
        fi
        if grep -qE '\baddl\b' "$work/narrow.s" && grep -qE '\bcmpl\b' "$work/narrow.s"; then
            ok "narrow (the i32 loop emits addl/cmpl)"
        else
            bad "narrow (the i32 loop emits addl/cmpl)" \
                "assembly has no 32-bit loop op: $(grep -cE '\baddl\b|\bcmpl\b' "$work/narrow.s" 2>/dev/null || echo 0)"
        fi
    else
        bad "narrow (the narrowed core loop builds)" "$(tail -2 "$work/narrow.log" | tr '\n' ' ')"
    fi
    if "$tandem" build --backend=own --no-std -O3 --keep "$work/wide.tdm" \
        -o "$work/wide" >"$work/wide.log" 2>&1; then
        if grep -qE '\baddl\b' "$work/wide.s"; then
            bad "narrow (an out-of-range bound stays i64)" "found a 32-bit increment"
        else
            ok "narrow (an out-of-range bound stays i64)"
        fi
    else
        bad "narrow (the out-of-range control builds)" "$(tail -2 "$work/wide.log" | tr '\n' ' ')"
    fi
    if "$tandem" build --backend=own --no-std -O0 --keep "$work/narrow.tdm" \
        -o "$work/narrow0" >"$work/narrow0.log" 2>&1; then
        if grep -qE '\baddl\b' "$work/narrow0.s"; then
            bad "narrow (-O0 keeps the frame-slot oracle)" "found a 32-bit increment"
        else
            ok "narrow (-O0 keeps the frame-slot oracle)"
        fi
    else
        bad "narrow (the -O0 control builds)" "$(tail -2 "$work/narrow0.log" | tr '\n' ' ')"
    fi
fi

# ------------------------------------------------------- conflict markers
#
# A conflict marker that reaches a commit is a night of the crew's time: a
# committed marker in src/core.tdm surfaced as a parse error at a line nowhere
# near it, and one in tests/README.md made every branch that touched the block
# table conflict on a marker that no longer existed on its own side. Neither was
# caught by anything, because a marker is legal text to every tool in the tree.
#
# The marker lines checked are the three that open a conflict block, each with
# its trailing space: `<<<<<<< ours`, `||||||| base` and `>>>>>>> theirs`. A bare
# `=======` is deliberately not checked -- it is the underline of a Markdown
# heading and appears in these documents by design.
if wanted tree; then
    markers_in() {
        git -C "$1" grep -lE '^(<<<<<<< |\|\|\|\|\|\|\| |>>>>>>> )' -- . 2>/dev/null
    }

    # The check must fire on a tree that carries one, or a clean answer below
    # proves only that the pattern matches nothing.
    mkdir -p "$work/marked"
    git -C "$work/marked" init -q 2>/dev/null
    printf 'a\n<<<<<<< HEAD\nb\n=======\nc\n>>>>>>> other\n' >"$work/marked/conflict.txt"
    git -C "$work/marked" add -A 2>/dev/null
    if markers_in "$work/marked" >/dev/null; then
        ok "tree (the marker check fires on a tree that has one)"
    else
        bad tree "the marker check found nothing in a tree it was just given a marker in"
    fi

    if out=$(markers_in "$root"); then
        bad tree "tracked files carry conflict markers: $(printf '%s' "$out" | tr '\n' ' ')"
    else
        ok "tree (no tracked file carries a conflict marker)"
    fi
fi

# ------------------------------------------------------- own backend SSE
#
# compiler/x64_sse.c lowers f64 (SSE2) instructions. The test compiles the
# unit with the frame-slot helpers and executes every emitted operation, so a
# wrong ucomisd predicate, conversion or NaN-boxing step fails here before the
# whole own backend has to build.
if wanted sse; then
    if out=$("$here/x64-sse.sh" 2>&1); then
        ok "sse ($(printf '%s' "$out" | tail -1))"
    else
        bad sse "$(printf '%s' "$out" | tail -3 | tr '\n' ' ')"
    fi
fi

# ----------------------------------------------------------------- x64-cabi
#
# The own backend's C-ABI call planner (compiler/x64_cabi.c): the SysV x86-64
# argument and return placement, including structs passed by value. The script
# builds its unit test with the system C compiler and runs a generated assembly
# caller and callee against C functions built by that compiler.

if wanted x64-cabi; then
    if out=$("$here/x64-cabi.sh" 2>&1); then
        ok x64-cabi
    else
        bad x64-cabi "$(printf '%s' "$out" | tr '\n' '|')"
    fi
fi

# ------------------------------------------------------------- closure ABI
#
# compiler/x64_closure.c owns the closure environment layout and the x86-64
# closure call sequence, and is checked on its own: the emitter produces the
# assembly of an indirect call through an Fn object, the assembly is assembled,
# and the call runs against a C closure body that checks the convention
# (self in rdi, argc in esi, a0..a3 in rdx, rcx, r8, r9, a4 and a5 on the
# stack). A wrong offset or a misaligned stack fails the run, not a text match.
if wanted closure; then
    if [ ! -f "$root/compiler/x64.h" ] || [ ! -f "$root/compiler/ir.h" ]; then
        skip_group closure "the own backend headers are not in this tree yet"
    elif ! ${CC:-cc} -std=c11 -O1 -I "$root/compiler" "$root/tests/x64-closure.c" \
            "$root/compiler/ir.c" "$root/compiler/x64_closure.c" \
            "$root/compiler/util.c" -o "$work/closure-gen" >"$work/closure-gen.err" 2>&1; then
        bad closure-build "$(tr '\n' '|' <"$work/closure-gen.err")"
    elif ! out=$("$work/closure-gen" "$work/closure.s" 2>&1); then
        bad closure-checks "$(printf '%s' "$out" | tr '\n' '|')"
    elif ! ${CC:-cc} -std=c11 -O1 -I "$root/runtime" "$root/tests/x64-closure-run.c" \
            "$work/closure.s" -o "$work/closure-run" >"$work/closure-run.err" 2>&1; then
        bad closure-assemble "$(tr '\n' '|' <"$work/closure-run.err")"
    elif ! out=$("$work/closure-run" 2>&1); then
        bad closure-call "$(printf '%s' "$out" | tr '\n' '|')"
    else
        ok closure-call
        printf '      %s\n' "$out"
    fi
fi

# --------------------------------------------------- own backend strings
#
# compiler/x64_strcol.c lowers string, array, Map and Set operations to the
# runtime entry points and inline fast paths. The test assembles the emitted
# x86-64 text and runs every fast path and fallback against runtime stubs.
if wanted strcol; then
    if out=$("$here/x64-strcol.sh" 2>&1); then
        ok "strcol ($(printf '%s' "$out" | tail -1))"
    else
        bad strcol "$(printf '%s' "$out" | tail -3 | tr '\n' ' ')"
    fi
fi

# -------------------------------------------------------------- darwin-link
#
# Produced programs have broken on Darwin three ways in a row: an undefined
# weak symbol (x64_cabi_enter, __start_tandem_gc_maps), a dependency defined
# only in the compiler binary instead of the produced program
# (tandem_exe_path), and constructs clang rejects on Darwin (alias attribute,
# weak_import, undefined weak arrays). There is no Darwin sysroot on this host,
# so the gate inspects the runtime objects linked into produced programs and
# scans the source for the rejected constructs. Controls prove each probe can
# report a failure.
if wanted darwin-link; then
    if command -v nm >/dev/null 2>&1; then
        tmplink=$(cd "$(mktemp -d)" && pwd -P)
        rtflags="-O1 -c -fno-strict-aliasing -fno-omit-frame-pointer -pthread -DTANDEM_NO_SQLITE -DTANDEM_NO_ZSTD -DTANDEM_NO_LZMA -I $root/runtime"
        undef_weak() {
            nm -P "$@" 2>/dev/null | awk '$2 == "w" || $2 == "v" { print $1 }' | sort -u
        }
        def_syms() {
            nm -P "$@" 2>/dev/null | awk '$2 ~ /^[TtDdBbRrVvWw]$/ { print $1 }' | sort -u
        }
        scan_alias() {
            grep -nE '__attribute__[[:space:]]*\(\([^)]*alias[[:space:]]*\(' "$@" 2>/dev/null
        }
        scan_weak_import() {
            grep -nE 'weak_import' "$@" 2>/dev/null
        }
        scan_weak_array() {
            awk 'BEGIN { RS = ";" }
                 { s = $0; gsub(/\n/, " ", s)
                   if (s ~ /extern/ && s ~ /__attribute__\(\([^)]*weak/ && s ~ /\[/)
                     print FILENAME ": weak array extern: " s }' "$@"
        }

        # Control: an object with an undefined weak reference must be reported.
        printf 'extern int tdm_missing_hook(void) __attribute__((weak));\nint use(void) { return tdm_missing_hook ? tdm_missing_hook() : 0; }\n' >"$tmplink/control-weak.c"
        if cc -c "$tmplink/control-weak.c" -o "$tmplink/control-weak.o" 2>"$tmplink/control.log"; then
            in=$(undef_weak "$tmplink/control-weak.o")
            if [ "$in" = "tdm_missing_hook" ]; then
                ok "darwin-link (control: undefined weak symbol is reported)"
            else
                bad darwin-link "control weak object was not reported: $in"
            fi
        else
            bad darwin-link "control weak object did not compile: $(tr '\n' ' ' <"$tmplink/control.log")"
        fi
        # Control: a reference without a definition must have no tandem_exe_path.
        printf '#include <stddef.h>\n#include <stdbool.h>\nextern bool tandem_exe_path(char *, size_t);\nbool use_exe(char *b, size_t n) { return tandem_exe_path(b, n); }\n' >"$tmplink/control-exe.c"
        if cc -c "$tmplink/control-exe.c" -o "$tmplink/control-exe.o" 2>"$tmplink/control.log"; then
            if def_syms "$tmplink/control-exe.o" | grep -qx tandem_exe_path; then
                bad darwin-link "control object falsely appeared to define tandem_exe_path"
            else
                ok "darwin-link (control: missing tandem_exe_path definition is reported)"
            fi
        else
            bad darwin-link "control exe object did not compile: $(tr '\n' ' ' <"$tmplink/control.log")"
        fi
        # Control: the source probes must catch all three rejected constructs.
        cat >"$tmplink/control-bad.c" <<'CTRL'
extern int ghost[] __attribute__((weak));
extern int mirror[] __attribute__((weak, alias("ghost")));
extern int foreign(void) __attribute__((weak_import));
CTRL
        if [ -n "$(scan_alias "$tmplink/control-bad.c")" ] && \
           [ -n "$(scan_weak_import "$tmplink/control-bad.c")" ] && \
           [ -n "$(scan_weak_array "$tmplink/control-bad.c")" ]; then
            ok "darwin-link (control: alias, weak_import and undefined weak arrays are reported)"
        else
            bad darwin-link "control source was not fully reported by the Darwin construct probes"
        fi

        # Compile every runtime source the produced program links, with the
        # flags build.c uses, and inspect every object.
        sources=$(sed -n '/RUNTIME_SOURCES\[\] = {/,/};/p' "$root/compiler/build.c" |
            grep -o '"[a-z0-9_]*\.c"' | tr -d '"')
        rt_objs=""
        rt_compile_fail=""
        for src in $sources; do
            obj="$tmplink/${src%.c}.o"
            # shellcheck disable=SC2086
            if cc $rtflags "$root/runtime/$src" -o "$obj" 2>"$tmplink/rt.log"; then
                rt_objs="$rt_objs $obj"
            else
                rt_compile_fail="$rt_compile_fail $src"
            fi
        done
        if [ -n "$rt_compile_fail" ]; then
            bad darwin-link "runtime objects did not compile:$rt_compile_fail: $(tr '\n' ' ' <"$tmplink/rt.log")"
        else
            undef=$(undef_weak $rt_objs)
            if [ -z "$undef" ]; then
                ok "darwin-link (no runtime object linked into a produced program has an undefined weak symbol)"
            else
                bad darwin-link "undefined weak symbol(s) in runtime objects: $(printf '%s' "$undef" | tr '\n' ' ')"
            fi
            boundary_undef=$(nm -P $rt_objs 2>/dev/null |
                awk '($1 == "tandem_gc_maps_begin" || $1 == "tandem_gc_maps_end") && $2 !~ /^[VvWwRrDdBbTt]$/' | sort -u)
            if [ -z "$boundary_undef" ] &&
               def_syms $rt_objs | grep -qx tandem_gc_maps_begin &&
               def_syms $rt_objs | grep -qx tandem_gc_maps_end; then
                ok "darwin-link (both GC map boundary symbols are defined in the runtime objects)"
            else
                bad darwin-link "a GC map boundary symbol is undefined in the runtime objects"
            fi
            if def_syms $rt_objs | grep -qx tandem_exe_path; then
                ok "darwin-link (tandem_exe_path is defined in a runtime object)"
            else
                bad darwin-link "tandem_exe_path is not defined in any runtime object"
            fi
        fi

        # Source gate over runtime/ and compiler/x64*: nothing there may use a
        # construct clang rejects on Darwin.
        src_files=$(ls "$root"/runtime/*.c "$root"/runtime/*.h "$root"/compiler/x64*.c "$root"/compiler/x64*.h 2>/dev/null)
        bad_src=""
        if [ -n "$(scan_alias $src_files)" ]; then bad_src="$bad_src alias-attribute"; fi
        if [ -n "$(scan_weak_import $src_files)" ]; then bad_src="$bad_src weak_import"; fi
        if [ -n "$(scan_weak_array $src_files)" ]; then bad_src="$bad_src undefined-weak-array"; fi
        if [ -z "$bad_src" ]; then
            ok "darwin-link (runtime/ and compiler/x64* avoid Darwin-rejected constructs)"
        else
            bad darwin-link "Darwin-rejected construct(s) in runtime/ or compiler/x64*: $bad_src"
        fi

        # The Darwin branch itself: the executable path uses the Mach-O API,
        # and no alias attribute is active when __APPLE__ is defined.
        if grep -q "_NSGetExecutablePath" "$root/runtime/core.c" && \
           grep -q "tandem_gc_maps_begin" "$root/compiler/x64_gc.c" && \
           grep -q "tandem_gc_maps_end" "$root/compiler/x64_gc.c"; then
            ok "darwin-link (Darwin executable path and map boundary labels are emitted)"
        else
            bad darwin-link "Darwin branch or map boundary labels missing from the source"
        fi
        if awk '
            BEGIN { depth = 0; active = 1; bad = 0 }
            {
                line = $0
                if (line ~ /^[ \t]*#(if|ifdef|ifndef)/) {
                    stack[++depth] = active
                    if (line ~ /__APPLE__/) {
                        if (line ~ /ifndef/) active = 0
                        else if (line ~ /!/) active = 0
                        else active = active && 1
                    }
                } else if (line ~ /^[ \t]*#else/) {
                    if (depth > 0) active = stack[depth] && !active
                } else if (line ~ /^[ \t]*#elif/) {
                    if (depth > 0) active = stack[depth] && !active
                } else if (line ~ /^[ \t]*#endif/) {
                    if (depth > 0) active = stack[depth--]
                } else if (active && line ~ /alias[ \t]*\(/) {
                    bad = 1
                }
            }
            END { exit bad }
        ' "$root/runtime/core.c"; then
            ok "darwin-link (no alias attribute under __APPLE__ in runtime/core.c)"
        else
            bad darwin-link "runtime/core.c uses an alias attribute in the Darwin branch"
        fi

        # No runtime file may fall back to the GNU-ld section bounds or a local
        # extern for tandem_exe_path.
        if grep -q "__start_tandem_gc_maps\|__stop_tandem_gc_maps\|extern bool tandem_exe_path" \
                "$root/runtime/core.c" "$root/runtime/dyn.c" "$root/runtime/cabi.c"; then
            bad darwin-link "GNU-ld section bounds or local tandem_exe_path extern remain in the runtime"
        else
            ok "darwin-link (no GNU-ld map bounds or local tandem_exe_path extern in the runtime)"
        fi
        rm -rf "$tmplink"
    else
        skip_group darwin-link "no nm here"
    fi
fi

# --------------------------------------------------------------- weak-hooks
#
# An optional lowering hook declared weak with no definition links on GNU ld
# (an undefined weak reads as 0) but fails ld64 on Darwin with an undefined
# symbol, which is how macOS builds of tandem broke over x64_cabi_enter. The
# built compiler must carry no undefined weak symbol at all.

if wanted weak-hooks; then
    if command -v nm >/dev/null 2>&1; then
        weak_undefs() {
            nm -P "$@" 2>/dev/null | awk '$2 == "w" || $2 == "v" { print $1 }' | sort -u
        }
        weak_defs() {
            nm -P "$@" 2>/dev/null | awk '$2 ~ /^[TtDdBbRr]$/ { print $1 }' | sort -u
        }
        # Control: an object with an undefined weak reference and no definition
        # must be reported by the same filter, or a clean answer proves nothing.
        printf 'extern int tdm_missing_hook(void) __attribute__((weak));\nint use(void) { return tdm_missing_hook ? tdm_missing_hook() : 0; }\n' >"$work/weak.c"
        if cc -c "$work/weak.c" -o "$work/weak.o" 2>"$work/weak.log"; then
            in=$(weak_undefs "$work/weak.o" | comm -23 - <(weak_defs "$work/weak.o"))
            if [ "$in" = "tdm_missing_hook" ]; then
                ok "weak-hooks (the check reports an undefined weak symbol in a control object)"
            else
                bad weak-hooks "the control object's undefined weak symbol was not reported: $in"
            fi
        else
            bad weak-hooks "the control object did not compile: $(cat "$work/weak.log" | tr '\n' ' ')"
        fi
        # Every weak reference in the compiler's own objects must be answered by
        # a definition in those objects. GNU ld links an undefined weak as 0;
        # ld64 on Darwin refuses it at link time.
        missing=$(weak_undefs "$root"/compiler/*.o | comm -23 - <(weak_defs "$root"/compiler/*.o))
        if [ -z "$missing" ]; then
            ok "weak-hooks (every weak hook x64.c references is defined in the compiler objects)"
        else
            bad weak-hooks "undefined weak symbol(s) in compiler objects: $(printf '%s' "$missing" | tr '\n' ' ')"
        fi
    else
        skip_group weak-hooks "no nm here"
    fi
fi

# --------------------------------------------------------------- own-parity
#
# docs/own-parity.md is the own-backend parity ledger: a row for every suite
# tests/own-suite.sh knows and every user-visible capability, with the commit
# the counts were recorded at. The check fails on a missing or unknown suite
# row, a malformed row, a missing or unknown recorded commit, and, when a tally
# from a real run is supplied, a count that differs from that run. The controls
# tamper with copies of the ledger and a tally so a clean answer proves the
# checks fire.
if wanted own-parity; then
    if bash "$here/own-parity-check.sh" >"$work/own-parity.out" 2>&1; then
        ok "own-parity ($(cat "$work/own-parity.out"))"
    else
        bad own-parity "$(tr '\n' ' ' <"$work/own-parity.out")"
    fi

    pw="$work/own-parity"
    mkdir -p "$pw"
    ledger="$root/docs/own-parity.md"

    if ! grep -v '^| run\.sh |' "$ledger" > "$pw/missing.md"; then
        bad own-parity-control "could not read $ledger"
    elif bash "$here/own-parity-check.sh" --ledger "$pw/missing.md" \
            >"$pw/missing.out" 2>&1; then
        bad own-parity-control "a ledger missing the run.sh row was accepted"
    elif ! grep -q 'run\.sh' "$pw/missing.out"; then
        bad own-parity-control "missing run.sh row was refused without naming it: $(tr '\n' ' ' <"$pw/missing.out")"
    else
        ok "own-parity (control: a missing suite row is refused)"
    fi

    cp "$ledger" "$pw/unknown.md"
    printf '| bogus.sh | PASS | PASS | 1 | 0 | green |\n' >> "$pw/unknown.md"
    if bash "$here/own-parity-check.sh" --ledger "$pw/unknown.md" \
            >"$pw/unknown.out" 2>&1; then
        bad own-parity-control "a ledger naming an unknown suite was accepted"
    elif ! grep -q 'bogus\.sh' "$pw/unknown.out"; then
        bad own-parity-control "unknown suite row was refused without naming it: $(tr '\n' ' ' <"$pw/unknown.out")"
    else
        ok "own-parity (control: an unknown suite row is refused)"
    fi

    grep -v '^Counts recorded at commit ' "$ledger" > "$pw/nocommit.md"
    if bash "$here/own-parity-check.sh" --ledger "$pw/nocommit.md" \
            >"$pw/nocommit.out" 2>&1; then
        bad own-parity-control "a ledger with no recorded commit was accepted"
    elif ! grep -q 'does not name the commit' "$pw/nocommit.out"; then
        bad own-parity-control "missing recorded commit was refused without saying so: $(tr '\n' ' ' <"$pw/nocommit.out")"
    else
        ok "own-parity (control: a ledger with no recorded commit is refused)"
    fi

    sed 's/^Counts recorded at commit `[0-9a-f]*`/Counts recorded at commit `0000000000000000000000000000000000000000`/' \
        "$ledger" > "$pw/badcommit.md"
    if bash "$here/own-parity-check.sh" --ledger "$pw/badcommit.md" \
            >"$pw/badcommit.out" 2>&1; then
        bad own-parity-control "a ledger naming an unknown commit was accepted"
    elif ! grep -q 'not in this tree' "$pw/badcommit.out"; then
        bad own-parity-control "unknown commit was refused without saying so: $(tr '\n' ' ' <"$pw/badcommit.out")"
    else
        ok "own-parity (control: a ledger naming an unknown commit is refused)"
    fi

    # A shallow clone's history stops before the recorded commit: the guard
    # must accept the sha's shape and print the skip instead of failing CI.
    sx="$pw/shallow-src"
    sc="$pw/shallow-clone"
    mkdir -p "$sx/tests" "$sx/docs"
    cp "$here/own-parity-check.sh" "$here/own-suite.sh" "$sx/tests/"
    cp "$ledger" "$sx/docs/own-parity.md"
    # The fixture commits are written with hash-object so the control needs no
    # git identity (a CI runner has none).
    if git -C "$sx" init -q && git -C "$sx" symbolic-ref HEAD refs/heads/main &&
       git -C "$sx" add -A; then
        tree1=$(git -C "$sx" write-tree)
        oldsha=$(printf 'tree %s\nauthor a <a@b> 0 +0000\ncommitter a <a@b> 0 +0000\n\none\n' "$tree1" |
            git -C "$sx" hash-object -w -t commit --stdin)
        sed "s/^Counts recorded at commit \`[0-9a-f]*\`/Counts recorded at commit \`$oldsha\`/" \
            "$ledger" > "$sx/docs/own-parity.md"
        git -C "$sx" add -A
        tree2=$(git -C "$sx" write-tree)
        newsha=$(printf 'tree %s\nparent %s\nauthor a <a@b> 0 +0000\ncommitter a <a@b> 0 +0000\n\ntwo\n' "$tree2" "$oldsha" |
            git -C "$sx" hash-object -w -t commit --stdin)
        if git -C "$sx" update-ref refs/heads/main "$newsha" &&
           git clone -q --depth 1 "file://$sx" "$sc"; then
            if bash "$sc/tests/own-parity-check.sh" >"$pw/shallow.out" 2>&1 &&
               grep -q 'shallow clone' "$pw/shallow.out"; then
                ok "own-parity (control: a commit outside a shallow clone's history is skipped with a note)"
            else
                bad own-parity-control "shallow clone check: $(tr '\n' ' ' <"$pw/shallow.out")"
            fi
        else
            bad own-parity-control "could not build the shallow clone fixture"
        fi
    else
        bad own-parity-control "could not create the shallow fixture repository"
    fi

    # Change the first capability row whose own status is FAIL to PASS while
    # leaving its state open: the guard must reject the inconsistency whatever
    # the row's current counts are.
    awk -F'|' -v OFS='|' '
        function trim(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s }
        /^## / { in_cap = ($0 ~ /^## Capabilities/); print; next }
        in_cap && /^\|/ {
            name = trim($2)
            if (!done && name != "" && name != "capability" && name !~ /^-+$/ && trim($4) == "FAIL") {
                $4 = " PASS "
                done = 1
            }
        }
        { print }
    ' "$ledger" > "$pw/badcap.md"
    if bash "$here/own-parity-check.sh" --ledger "$pw/badcap.md" \
            >"$pw/badcap.out" 2>&1; then
        bad own-parity-control "a capability row ticked PASS without green was accepted"
    elif ! grep -q 'not ticked green' "$pw/badcap.out"; then
        bad own-parity-control "inconsistent capability row was refused without saying so: $(tr '\n' ' ' <"$pw/badcap.out")"
    else
        ok "own-parity (control: a capability row with an inconsistent state is refused)"
    fi

    awk -F'|' '
        function trim(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s }
        /^\|/ {
            name = trim($2)
            if (name ~ /^[a-z0-9-]+\.sh$/) {
                printf "| %s | %s | %s | %s |\n", name, trim($4), trim($5), trim($6)
            }
        }
    ' "$ledger" > "$pw/tally-ok.md"
    if bash "$here/own-parity-check.sh" --tally "$pw/tally-ok.md" \
            >"$pw/tally-ok.out" 2>&1; then
        ok "own-parity (a tally that matches the ledger is accepted)"
    else
        bad own-parity-control "a matching tally was refused: $(tr '\n' ' ' <"$pw/tally-ok.out")"
    fi

    awk -F'|' -v OFS='|' '
        function trim(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s }
        $2 ~ /^[ \t]*run\.sh[ \t]*$/ && !done {
            $5 = " " (trim($5) + 1) " "
            done = 1
        }
        { print }
    ' "$pw/tally-ok.md" > "$pw/tally-bad.md"
    if bash "$here/own-parity-check.sh" --tally "$pw/tally-bad.md" \
            >"$pw/tally-bad.out" 2>&1; then
        bad own-parity-control "a tally whose run.sh count differs was accepted"
    elif ! grep -q 'do not match' "$pw/tally-bad.out"; then
        bad own-parity-control "differing tally was refused without saying so: $(tr '\n' ' ' <"$pw/tally-bad.out")"
    else
        ok "own-parity (control: a differing tally count is refused)"
    fi
fi

# ------------------------------------------------------------ runtime port
# Each Tandem port (runtime-in-Tandem stage, docs/without-llvm.md): in runtime/tdm/ is compared with
# its C twin on the same inputs by its test in tests/runtime-port/. The C file
# stays the default; the differential is what makes a port selectable.
if wanted runtime-port; then
    if out=$("$here/runtime-port.sh" 2>&1); then
        ok "runtime-port ($(printf '%s' "$out" | tail -n 1))"
    else
        bad runtime-port "$(printf '%s' "$out" | tr '\n' '|')"
    fi
fi

# ------------------------------------------------------------ runtime cache
# The Tandem runtime port modules are compiled on first use into the cache,
# which parallel builds share. Each object must appear whole and its IR scratch
# file must belong to one build: a shared scratch name or a directly written
# object failed every case in a parallel run (30 Dec, #847).
if wanted runtime-cache; then
    rcache=$work/rcache
    mkdir -p "$rcache/src"
    printf 'println("ok");\n' >"$rcache/src/p.tdm"
    for backend in llvm own; do
        # The own backend links through ld.lld; a runner without one cannot
        # build there at all, so that half is skipped rather than failed.
        if [ "$backend" = own ] && ! command -v ld.lld >/dev/null 2>&1 &&
            [ ! -x "$root/toolchain/bin/ld.lld" ]; then
            continue
        fi
        pids=""
        for i in 1 2 3 4; do
            XDG_CACHE_HOME="$rcache/cache-$backend" TANDEM_BACKEND=$backend \
                "$tandem" build "$rcache/src/p.tdm" \
                -o "$rcache/p$backend-$i" >"$rcache/$backend-$i.err" 2>&1 &
            pids="$pids $!"
        done
        rcfail=0
        for p in $pids; do
            wait "$p" || rcfail=$((rcfail + 1))
        done
        if [ "$rcfail" -ne 0 ]; then
            bad runtime-cache "parallel $backend first builds failed: $(tr '\n' '|' <"$rcache/$backend-1.err")"
        else
            ok "runtime-cache ($backend: four parallel first builds share one cache)"
        fi
    done
fi

printf '\n%d/%d passed' "$pass" "$((pass + fail))"
if [ "$skip" -gt 0 ]; then printf ' (%d groups skipped)' "$skip"; fi
printf '\n'
[ "$fail" = 0 ]
