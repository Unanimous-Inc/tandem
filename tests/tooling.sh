#!/usr/bin/env bash
# Tooling tests: the commands that are not "compile a program".
#
#   ./tests/tooling.sh            every check
#   ./tests/tooling.sh fmt        only the groups whose name contains "fmt";
#                                 a name that matches no group is an error
#
#   ./tests/tooling.sh --check-case-count   print the documented case counts
#   ./tests/tooling.sh --write-case-count   rewrite them from the tree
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

work=$(mktemp -d)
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
    "" | --write-case-count | --check-case-count)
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
# The number of .tdm files in tests/cases is written in five places across
# README.md and MANIFESTO.md, inside markers a machine can find and rewrite:
#
#     <!--case-count-->415<!--/case-count-->
#
# The prose around a marker never carries the number, so nothing has to be read
# to know where the count lives and nothing outside a marker can drift. Before
# the markers, the places were *discovered* by two awk patterns -- "N cases" in
# prose, and the `| Test cases | N |` row -- which meant a reworded sentence
# silently dropped a place out of the check and nothing noticed. The check now
# asserts the number of markers too, so a place that disappears is a failure
# rather than a quieter check.
#
# The comparison is a gate everywhere: a pull request whose count is stale fails
# here, before it merges, and a case-adding PR therefore has to run
# `--write-case-count`, which rewrites the markers mechanically. It used to fail
# only on a push to main, on the theory that main's own run would catch a stale
# count. It does not: main goes red *after* the merge, where no pull request can
# carry the fix, and several did exactly that in one night. The count is a fact
# about the tree, so the tree's own check is where it belongs.

# The number of case files in the tree.
case_count() {
    ( cd "$root" && ls tests/cases/*.tdm 2>/dev/null | wc -l | tr -d ' ' )
}

# The markers, and how many of them the documents are expected to hold. One
# place: the evidence bullet in MANIFESTO. It used to be five, across README and
# MANIFESTO, and six copies of a directory listing drifted from each other as
# well as from the tree after every second case-adding merge; a claim worth
# stating once is worth stating once. This number is asserted by the case-count
# group, so a marker that disappears takes a check with it instead of shrinking
# the check silently.
#
#     <!--case-count-->420<!--/case-count-->
case_count_markers_expected() { echo 1; }

# case_count_places: one "doc:line:value" per marker, in file order. A line may
# hold more than one marker; either way the value is what sits between the two
# comment markers and nothing else.
case_count_places() {
    local doc
    for doc in README.md MANIFESTO.md; do
        [ -f "$root/$doc" ] || continue
        awk -v doc="$doc" '
            {
                line = $0
                while ((i = index(line, "<!--case-count-->")) > 0) {
                    rest = substr(line, i + length("<!--case-count-->"))
                    j = index(rest, "<!--/case-count-->")
                    if (j == 0) break
                    printf "%s:%d:%s\n", doc, NR, substr(rest, 1, j - 1)
                    line = substr(rest, j + length("<!--/case-count-->"))
                }
            }' "$root/$doc"
    done
}

# case_count_write N: rewrite the value inside every marker to N, in place, and
# leave every other byte of the file alone. The rewrite is idempotent: when the
# count already agrees the file is written to a temporary and compared, so the
# working tree stays clean and an empty diff stays empty.
case_count_write() {
    local want=$1 doc tmp
    for doc in README.md MANIFESTO.md; do
        [ -f "$root/$doc" ] || continue
        tmp="$work/$(basename "$doc").count"
        awk -v want="$want" '
            {
                line = $0; out = ""
                while ((i = index(line, "<!--case-count-->")) > 0) {
                    out = out substr(line, 1, i - 1 + length("<!--case-count-->")) want
                    rest = substr(line, i + length("<!--case-count-->"))
                    j = index(rest, "<!--/case-count-->")
                    if (j == 0) { out = out rest; line = ""; break }
                    out = out "<!--/case-count-->"
                    line = substr(rest, j + length("<!--/case-count-->"))
                }
                print out line
            }' "$root/$doc" >"$tmp" && cmp -s "$tmp" "$root/$doc" || cp "$tmp" "$root/$doc"
    done
}

# case_count_stale N: prints the places whose number is not N; returns 1 when
# there is at least one.
case_count_stale() {
    local want=$1 stale=0 doc line value
    while IFS=: read -r doc line value; do
        [ -n "$doc" ] || continue
        if [ "$value" != "$want" ]; then
            printf '%s:%s says %s\n' "$doc" "$line" "$value"
            stale=1
        fi
    done <<<"$(case_count_places)"
    return "$stale"
}

# has_command NAME: does this build have the subcommand?
has_command() {
    "$tandem" "$1" --help >/dev/null 2>&1
}

case "$(basename "$0") $*" in
    *" --write-case-count"*)
        n=$(case_count)
        case_count_write "$n"
        printf 'case-count: %s places set to %s (tests/cases holds %s files)\n' \
            "$(case_count_places | wc -l | tr -d ' ')" "$n" "$n"
        exit 0
        ;;
    *" --check-case-count"*)
        n=$(case_count)
        if stale=$(case_count_stale "$n"); then
            printf 'case-count: %s places agree with %s case files\n' \
                "$(case_count_places | wc -l | tr -d ' ')" "$n"
            exit 0
        fi
        printf 'case-count: tests/cases holds %s files; these disagree:\n%s\n' "$n" "$stale"
        printf 'run ./tests/tooling.sh --write-case-count to fix them\n'
        exit 1
        ;;
esac

# ---------------------------------------------------------------- formatter

if wanted fmt; then
    if ! has_command fmt; then
        skip_group fmt "no fmt command"
    else
        # A file already in canonical form is left alone and check is quiet.
        mkdir -p "$work/clean"
        cat >"$work/clean/a.tdm" <<'TDM'
// Adds two numbers.
fn add(a: number, b: number): number {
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
        printf 'fn f( a:number,b:number ):number{return a+b;}\n' >"$work/dirty/a.tdm"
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
fn f(a: number, b: number): number {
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
fn g(): number {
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
fn many(a: number, b: number, c: number, d: number, e: number, f: number, g: number, h: number, i: number): void {
  println(a);
}
TDM
        "$tandem" fmt "$work/calls.tdm" 2>/dev/null
        if grep -q '^const small = short(1, 2);$' "$work/calls.tdm" &&
            grep -q '^const wide = nbodyStep(solarSystem(), 0.01, 100, true, "label", 42, 3.5, false, "another", 7, 8, 9);$' "$work/calls.tdm" &&
            grep -q '^const nested = outer($' "$work/calls.tdm" &&
            grep -q '^  inner(1, 2),$' "$work/calls.tdm" &&
            grep -q '^);$' "$work/calls.tdm" &&
            grep -q '^fn many($' "$work/calls.tdm" &&
            grep -q '^  a: number,$' "$work/calls.tdm" &&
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
fn f(): number[] { return [1]; }
fn g(): number[][] {
  return [[1]];
}
fn h(x: number): string[] {
  return [String(x)];
}
fn p(): Point { return { x: 1, y: 2 }; }
fn q(box: { x: number }): number { return box.x; }
const arrow = (): { n: number } => ({ n: 1 });
TDM
        "$tandem" fmt "$work/retarr.tdm" 2>/dev/null
        cat >"$work/retarr.want.tdm" <<'TDM'
fn f(): number[] {
  return [1];
}
fn g(): number[][] {
  return [[1]];
}
fn h(x: number): string[] {
  return [String(x)];
}
fn p(): Point {
  return { x: 1, y: 2 };
}
fn q(box: { x: number }): number {
  return box.x;
}
const arrow = (): { n: number } => ({ n: 1 });
TDM
        if cmp -s "$work/retarr.tdm" "$work/retarr.want.tdm"; then
            ok fmt-array-return-type
        else
            bad fmt-array-return-type "got: $(tr '\n' '|' <"$work/retarr.tdm")"
        fi

        # A constrained type parameter is three words in a row inside `<...>`,
        # and every word in a type-argument list hugs its predecessor. That is
        # right for `Box<number>` and wrong for `T extends number`: hugging both
        # produced `Textendsnumber`, which no longer parses. A whole-tree pass
        # of that shape left two demos that could not compile, and the fixed
        # point could not see it, because the broken text was its own output.
        # The format is asserted *and* the result is fed back to the compiler:
        # text that is canonically formatted and does not parse is the failure
        # that got through, so the bytes alone are not enough.
        cat >"$work/generic.tdm" <<'TDM'
fn clamp<T extends number>(value: T, lo: T, hi: T): T {
  return value;
}

println(String(clamp(5, 1, 10)));
TDM
        "$tandem" fmt "$work/generic.tdm" 2>/dev/null
        if grep -q '^fn clamp<T extends number>(value: T, lo: T, hi: T): T {$' "$work/generic.tdm" &&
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
fn add(a: number, b: number): number {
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
fn unused_helper(): number {
  return 1;
}

fn work(scale: number): number {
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

fn shadow(scale: number): number {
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
fn scale(x: number, k: number): number {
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
const xs: number[] = [];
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

fi

# ---------------------------------------------------------------------- ids
#
# The host and method ids, and the host tags: no two names may share a number,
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
    else
        ok hostids-unique
        ok hostids-manifest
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
# Both prose ("383 cases") and the summary table (`| Test cases | 383 |`) are
# checked, because the table is the one a reader trusts and the one a script
# cannot see.
if wanted case-count; then
    cases=$(case_count)
    expected=$(case_count_markers_expected)
    places=$(case_count_places)
    found=$(printf '%s' "$places" | grep -c . || true)
    if [ "$cases" -eq 0 ]; then
        bad case-count "found no .tdm files under tests/cases"
    elif [ "$found" != "$expected" ]; then
        # A marker that disappears takes its check with it. The count of places
        # is therefore a fact to assert, not a number to report: the documents
        # are supposed to mark five, and four markers would pass every other
        # check in this group while checking one place less.
        bad case-count "the documents mark $found places, expected $expected (\`<!--case-count-->N<!--/case-count-->\`)"
    else
        low=""
        high=""
        while IFS=: read -r doc line claimed; do
            [ -n "$doc" ] || continue
            case "$claimed" in
                '' | *[!0-9]*)
                    low="$low $doc:$line is not a number ($claimed);"
                    continue
                    ;;
            esac
            if [ "$claimed" -lt "$cases" ]; then
                low="$low $doc:$line says $claimed;"
            elif [ "$claimed" -gt "$cases" ]; then
                high="$high $doc:$line says $claimed;"
            fi
        done <<<"$places"
        # A branch that merges a base with new cases has to recount in the same
        # commit as the merge: two PRs can each be right for their own tree and
        # wrong together, and no check on one PR can see the union. See
        # tests/README.md.
        if [ -n "$low" ] || [ -n "$high" ]; then
            msg="tests/cases holds $cases programs."
            [ -n "$low" ] && msg="$msg Cases were added without bumping the count:$low"
            [ -n "$high" ] && msg="$msg Cases were removed without lowering the count:$high"
            bad case-count "$msg run ./tests/tooling.sh --write-case-count"
        else
            ok "case-count ($cases cases)"
        fi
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
if wanted case-numbers; then
    case_numbers=$(ls "$root"/tests/cases/*.tdm 2>/dev/null | sed 's|.*/||' |
                   sed -n 's/^\([0-9][0-9]*\)-.*/\1/p' | sort)
    duplicates=$(printf '%s\n' "$case_numbers" | uniq -d)
    if [ -n "$duplicates" ]; then
        msg=""
        while IFS= read -r n; do
            [ -n "$n" ] || continue
            count=$(printf '%s\n' "$case_numbers" | grep -cx "$n")
            names=$(ls "$root"/tests/cases/"$n"-*.tdm 2>/dev/null | sed 's|.*/||' |
                    tr '\n' ' ')
            [ -n "$msg" ] && msg="$msg; "
            msg="$msg$n names $count cases (${names% })"
        done <<<"$duplicates"
        highest=$(printf '%s\n' "$case_numbers" | sort -n | tail -1)
        free=$(printf '%03d' $((10#$highest + 1)))
        bad case-numbers "$msg. Next free number: $free"
    else
        ok "case-numbers ($(printf '%s\n' "$case_numbers" | grep -c .) distinct)"
    fi
fi

# ------------------------------------------------------- the case-count writer
#
# `--write-case-count` is the only supported way to move the documented count, and
# it sat unreachable below the unknown-filter guard for its whole life (#146), so
# every count since was either hand-edited or left stale. A helper with no test is
# how that stayed dead, so this runs it for real: a sandbox tree whose markers
# disagree with its cases, and the two flags held to what they promise.
#
# Idempotency is asserted here too, not assumed. The writer is the thing a
# case-adding PR runs, and a writer that rewrites a line it did not need to touch
# makes an empty diff look like a change -- which is how a "nothing to do" run
# silently becomes a commit nobody reviewed.
if wanted case-count-writer; then
    sandbox=$work/count-root
    mkdir -p "$sandbox/tests" "$sandbox/bin"
    ln -s "$root/tests/cases" "$sandbox/tests/cases"
    ln -s "$tandem" "$sandbox/bin/tandem"
    cp "$here/tooling.sh" "$sandbox/tests/tooling.sh"
    cases=$(case_count)
    wrong=$((cases - 7))
    {
        printf 'make test        # the case suite, then the tooling checks\n'
        printf '\nThe suite is <!--case-count-->%s<!--/case-count--> cases, one program each.\n' "$wrong"
    } >"$sandbox/README.md"
    {
        printf '5. **A body of evidence.** <!--case-count-->%s<!--/case-count--> test cases, 13 examples\n' "$wrong"
        printf '\nThe suite is <!--case-count-->%s<!--/case-count--> cases. Each one is a program.\n' "$wrong"
        printf '\n<!--case-count-->%s<!--/case-count--> cases, each a program\n' "$wrong"
        printf '\n| Test cases | <!--case-count-->%s<!--/case-count--> |\n' "$wrong"
    } >"$sandbox/MANIFESTO.md"

    if docs=$(bash "$sandbox/tests/tooling.sh" --check-case-count 2>&1); then
        bad case-count-writer "a stale count passed the check: $docs"
    elif ! printf '%s' "$docs" | grep -q "says $wrong"; then
        bad case-count-writer "the check named no stale place: $docs"
    elif ! out=$(bash "$sandbox/tests/tooling.sh" --write-case-count 2>&1) ||
        ! printf '%s' "$out" | grep -q "5 places set to $cases"; then
        bad case-count-writer "the writer did not set five places to $cases: $out"
    elif ! bash "$sandbox/tests/tooling.sh" --check-case-count >/dev/null 2>&1; then
        bad case-count-writer "the count was still stale after the writer ran"
    elif grep -qE "(^|[^0-9])$wrong([^0-9]|$)" "$sandbox/README.md" "$sandbox/MANIFESTO.md"; then
        bad case-count-writer "a marked place still holds the old number"
    else
        ok case-count-writer
    fi

    # Running it again on a tree that already agrees must change nothing, byte
    # for byte, in either document.
    before=$(cat "$sandbox/README.md" "$sandbox/MANIFESTO.md" | cksum)
    bash "$sandbox/tests/tooling.sh" --write-case-count >/dev/null 2>&1
    after=$(cat "$sandbox/README.md" "$sandbox/MANIFESTO.md" | cksum)
    if [ "$before" = "$after" ]; then
        ok "case-count-writer (a second run changes nothing)"
    else
        bad case-count-writer "a second run rewrote the documents: $before -> $after"
    fi
fi

# --------------------------------------------------- the count flags answer
#
# `--check-case-count` and `--write-case-count` are modes of this script, not
# names of groups. For their whole life the unknown-group guard ran before their
# dispatch, so both answered `no check group matches "--check-case-count"` and
# exited 2, and every drift was repaired by hand while the command that exists
# to repair it said it did not exist. The dispatch now sits above the guard.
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

    "$here/tooling.sh" --not-a-group >"$work/guard.err" 2>&1
    rc=$?
    if [ "$rc" = 2 ] && grep -q 'no check group matches' "$work/guard.err"; then
        ok "case-count-flags (an unknown group still exits 2)"
    else
        bad case-count-flags "an unknown group exited $rc: $(tr '\n' ' ' <"$work/guard.err")"
    fi
fi

printf '\n%d/%d passed' "$pass" "$((pass + fail))"
if [ "$skip" -gt 0 ]; then printf ' (%d groups skipped)' "$skip"; fi
printf '\n'
[ "$fail" = 0 ]
