#!/usr/bin/env bash
# Documentation facts: the claims in a document that a compiler can settle,
# compared with the compiler that is in this tree.
#
#   ./tests/docs.sh              every group
#   ./tests/docs.sh types        only the groups whose name contains "types";
#                                a name that matches no group is an error
#
# Groups:
#   version   the "Docs status" line in SPEC.md names the version in VERSION and
#             which tree it describes (the release itself, or main after it),
#             the commit it was checked at is one this tree's history contains,
#             and every three-part version number in SPEC.md is that same
#             version -- docs/*.md are not scanned, because they quote old
#             versions by design (docs/versioning.md, docs/benchmark-results.md).
#             When SPEC.md's primitive types differ from the tag v<VERSION>'s
#             README, the line must say the newer names are unreleased and that
#             the document is main, not the release.
#   keywords  the keyword list in SPEC.md is exactly the compiler's, both
#             directions
#   types     the primitive type names in SPEC.md are exactly the names the
#             checker accepts as an annotation, both directions
#   flags     the flags SPEC.md documents are exactly the flags `tandem
#             --help` prints, both directions
#   blocks    every ```tandem block in SPEC.md, README.md and docs/*.md either compiles,
#             or fails only with `Undefined variable` (a fragment whose names
#             come from the prose around it), and every ```tandem-refused block
#             is refused
#   tiers     the module tier table in docs/no-std.md equals the table generated
#             from the first-line declarations in every lib/ and std/ module
#   stages    every stage row in docs/without-llvm.md marked landed names only
#             files this tree holds and commands `tandem --help` prints, and
#             carries no status outside the three the document defines (an
#             `in flight` status may carry a trailing ` — ` note)
#
# A ```tandem-refused fence is how a document shows what the compiler refuses:
# a language reference that can only show what compiles cannot explain a type
# system at all. It is not a looser `tandem` block -- it asserts the opposite
# thing, and a block marked refused that the compiler accepts fails here with
# the sentence the reader would otherwise have been told wrong: that the doc
# claims a refusal the compiler does not perform. `tandem` fences are unchanged.
#
# The expected set is never a list in this file. The candidate pool is every
# quoted lowercase word in `compiler/*.c` and `compiler/*.h` -- a keyword and a
# type name both have to be a string the compiler compares against -- and each
# candidate's truth is read from the binary by compiling a two-line probe:
#
#   const <word> = 1; let t: <word> = 0;
#
# refused with `Expected a variable name` means <word> is a keyword; refused
# with `Unknown type` means it is not a type; no diagnostic at all means it is
# a primitive type the checker accepts. A word the pool misses and the
# documents name is still caught, because the documents' own entries are probed
# too. That is the whole point: the failure message names the file, the line and
# what the compiler actually answers, so a repair is a one-line edit rather than
# an investigation.
#
# Set DOCS_QUIET=1 to print only the failures and the tally.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=${TANDEM:-$root/bin/tandem}
readme=$root/README.md
spec=$root/SPEC.md

if [ ! -x "$tandem" ]; then
    echo "tests/docs.sh: build the compiler first (make)" >&2
    exit 2
fi

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT

pass=0
fail=0
skip=0

ok() {
    pass=$((pass + 1))
    [ -n "${DOCS_QUIET:-}" ] || printf 'ok    %s\n' "$1"
}

bad() {
    fail=$((fail + 1))
    printf 'FAIL  %s\n        %s\n' "$1" "$2"
}

skip_group() {
    skip=$((skip + 1))
    printf 'skip  %s (%s)\n' "$1" "$2"
}

filter=${1:-}

wanted() {
    case "$1" in
        *"$filter"*) return 0 ;;
        *) return 1 ;;
    esac
}

known_groups="version keywords types flags blocks tiers stages"

if [ -n "$filter" ]; then
    matched=0
    for g in $known_groups; do
        wanted "$g" && matched=1
    done
    if [ "$matched" -eq 0 ]; then
        printf 'tests/docs.sh: no check group matches "%s"\n' "$filter" >&2
        printf 'groups: %s\n' "$known_groups" >&2
        exit 2
    fi
fi

# ---- reading the document -------------------------------------------------

# The first fenced block after an exact heading line, and the line the block
# starts on. Prints "<line>\t<text>" per line so the caller can name a line.
fenced_after() {
    awk -v h="$2" '
        $0 == h { found = 1; next }
        found && /^```/ {
            if (inb) { exit }
            inb = 1; next
        }
        found && inb { printf "%d\t%s\n", NR, $0 }
    ' "$1"
}

# The first table after an exact heading line: "<line>\t<first cell>".
table_after() {
    awk -v h="$2" -F'|' '
        $0 == h { found = 1; next }
        found && /^\|/ {
            seen = 1
            cell = $2
            gsub(/^[ \t]+|[ \t]+$/, "", cell)
            if (cell == "" || cell ~ /^[-: ]+$/ || cell == "Flag") next
            printf "%d\t%s\n", NR, cell
            next
        }
        found && seen { exit }
    ' "$1"
}

# ---- asking the compiler --------------------------------------------------

# probe <keyword|type> <word> -> yes | no
# Two questions, two programs, because they are independent facts: `null` is a
# keyword *and* an annotation, and one program per word cannot answer both --
# the keyword is refused before the annotation is ever looked at.
#
#   keyword  `const <word> = 1;` is refused where it binds the name
#   type     `let t: <word> = undefined;` is not refused with `Unknown type`
#            (a type the value does not fit is still a type: the diagnostic is
#            the annotation doing its job, and it is not this question)
probe() {
    case $1 in
        keyword)
            printf 'const %s = 1;\n' "$2" > "$work/probe-kw.tdm"
            out=$("$tandem" check "$work/probe-kw.tdm" 2>&1)
            case "$out" in
                *"Expected a variable name"*) printf 'yes\n' ;;
                *) printf 'no\n' ;;
            esac
            ;;
        type)
            printf 'let t: %s = undefined;\n' "$2" > "$work/probe-ty.tdm"
            out=$("$tandem" check "$work/probe-ty.tdm" 2>&1)
            case "$out" in
                *"Unknown type"* | *"Expected a type"*) printf 'no\n' ;;
                *) printf 'yes\n' ;;
            esac
            ;;
    esac
}

# what the compiler actually answers for a word, in one sentence a reader can
# act on
truth_sentence() {
    case $1 in
        keyword)
            printf 'const %s = 1;\n' "$2" > "$work/probe-kw.tdm"
            out=$("$tandem" check "$work/probe-kw.tdm" 2>&1)
            if [ -z "$out" ]; then
                printf '%s compiles, so it is a name' "\`const $2 = 1;\`"
            else
                printf '%s is refused: %s' "\`const $2 = 1;\`" "$(printf '%s\n' "$out" | head -1 | sed "s#$work/probe-kw.tdm:##")"
            fi
            ;;
        type)
            printf 'let t: %s = undefined;\n' "$2" > "$work/probe-ty.tdm"
            out=$("$tandem" check "$work/probe-ty.tdm" 2>&1)
            if [ -z "$out" ]; then
                printf '%s is accepted' "\`let t: $2 = undefined;\`"
            else
                printf '%s is refused: %s' "\`let t: $2 = undefined;\`" "$(printf '%s\n' "$out" | head -1 | sed "s#$work/probe-ty.tdm:##")"
            fi
            ;;
    esac
}

# Every quoted lowercase word in the compiler, which is where a keyword and a
# type name both have to appear. Sorted so a run is reproducible.
pool_file() {
    if [ ! -s "$work/pool.txt" ]; then
        grep -ohE '"[a-z][a-z0-9]{0,11}"' "$root"/compiler/*.c "$root"/compiler/*.h 2>/dev/null |
            tr -d '"' | sort -u > "$work/pool.txt"
        # The ten numeric type names are known up front; the quoted-word pool
        # alone would miss a name that only appears through the table's data.
        printf '%s\n' i8 u8 i16 u16 i32 u32 i64 u64 f64 char >> "$work/pool.txt"
        sort -u "$work/pool.txt" -o "$work/pool.txt"
    fi
    printf '%s\n' "$work/pool.txt"
}

# truth <keyword|type> -> the sorted set the binary answers, one per line
truth_set() {
    want=$1
    out=$work/truth-$want.txt
    if [ ! -s "$out" ]; then
        : > "$out"
        cat "$(pool_file)" >> "$out"
        [ -s "$work/doc-$want.txt" ] && cat "$work/doc-$want.txt" >> "$out"
        sort -u "$out" -o "$out"
        while IFS= read -r w; do
            [ -n "$w" ] || continue
            [ "$(probe "$want" "$w")" = yes ] || continue
            printf '%s\n' "$w"
        done < "$out" | sort -u > "$out.new"
        mv "$out.new" "$out"
    fi
    printf '%s\n' "$out"
}

# ---- the groups -----------------------------------------------------------

group_version() {
    name=version
    if ! wanted "$name"; then return; fi

    line=$(grep -n '^\*\*Docs status:\*\*' "$spec" | head -1 | cut -d: -f1)
    if [ -z "$line" ]; then
        bad "$name: no Docs status line" \
            "SPEC.md has no line starting \`**Docs status:**\`; a document with no stated version cannot be wrong on the record"
        return
    fi

    status_text=$(sed -n "${line},$((line + 4))p" "$spec" | tr '\n' ' ')
    actual_version=$(tr -d '[:space:]' < "$root/VERSION")
    documented_tree=""
    if printf '%s\n' "$status_text" | grep -q "documents Tandem $actual_version\b"; then
        documented_tree=release
        ok "$name: the status line names the Tandem $actual_version release"
    elif printf '%s\n' "$status_text" | grep -q 'documents `main`' &&
         printf '%s\n' "$status_text" | grep -q "$actual_version"; then
        documented_tree=main
        ok "$name: the status line names main after Tandem $actual_version"
    else
        bad "$name: the status line names no version" \
            "SPEC.md:$line does not read like \`**Docs status:** documents Tandem <version>, checked against <commit>\`, or \`documents \\`main\\`\` after <version>"
    fi

    # The status line is where the version is stated; the install example is
    # where it was also written down, and a guard that reads only one of them
    # admits the other. `127.0.0.1` is not a version, so a number followed by a
    # dot is not counted.
    stray=0
    while IFS=: read -r at rest; do
        [ -n "$at" ] || continue
        v=$(printf '%s' "$rest" | grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | head -1)
        [ -n "$v" ] || continue
        [ "$v" = "$actual_version" ] && continue
        stray=$((stray + 1))
        bad "$name: SPEC.md:$at names $v, and VERSION says $actual_version" \
            "SPEC.md:$at ($(sed -n "${at}p" "$spec" | sed 's/^[[:space:]]*//' | cut -c1-72)) -- this tree's version is $actual_version"
    done < <(grep -nEo '(^|[^0-9.])[0-9]+\.[0-9]+\.[0-9]+([^0-9.]|$)' "$spec")
    [ "$stray" -eq 0 ] && ok "$name: every version number in SPEC.md is $actual_version"

    # The tag's README is the list the released binary answers for. When this
    # document's primitive types differ from it, it describes main and has to
    # say so and call the newer names unreleased -- the pairing that broke was
    # main's types presented under the release's version, and a cold author's
    # 4.13.0 binary refusing `f64`.
    if [ -n "$documented_tree" ] &&
       git -C "$root" rev-parse -q --verify "refs/tags/v$actual_version" >/dev/null 2>&1; then
        git -C "$root" show "v$actual_version:README.md" > "$work/tag-readme.md" 2>/dev/null || : > "$work/tag-readme.md"
        if [ -s "$work/tag-readme.md" ]; then
            fenced_after "$spec" '### Primitive types' | cut -f2 |
                tr -s ' \t' '\n' | grep -v '^$' | tr -d '`,;' | sort -u > "$work/doc-types-here.txt"
            fenced_after "$work/tag-readme.md" '### Primitive types' | cut -f2 |
                tr -s ' \t' '\n' | grep -v '^$' | tr -d '`,;' | sort -u > "$work/doc-types-tag.txt"
            if ! cmp -s "$work/doc-types-here.txt" "$work/doc-types-tag.txt"; then
                if [ "$documented_tree" = release ]; then
                    bad "$name: SPEC.md claims the Tandem $actual_version release but its primitive types are not the tag's" \
                        "SPEC.md's primitive types differ from v$actual_version:README.md, which is what the released binary accepts"
                elif printf '%s\n' "$status_text" | grep -q 'unreleased'; then
                    ok "$name: the primitive types are ahead of v$actual_version and the status line calls them unreleased"
                else
                    bad "$name: the primitive types are ahead of v$actual_version and the status line does not say so" \
                        "SPEC.md's primitive types differ from v$actual_version:README.md; the status line must call the newer names unreleased"
                fi
            fi
        fi
    fi

    claimed_commit=$(printf '%s\n' "$status_text" | grep -oE '`[0-9a-f]{7,40}`' | tr -d '`' | head -1)
    if [ -z "$claimed_commit" ]; then
        bad "$name: the status line names no commit" \
            "SPEC.md:$line has no commit hash, so no reader can say which tree was checked"
        return
    fi
    if [ "$(git -C "$root" rev-list --count HEAD 2>/dev/null || echo 1)" -le 1 ]; then
        skip_group "$name: the checked commit" "shallow clone: history does not reach $claimed_commit"
        return
    fi
    if ! git -C "$root" cat-file -e "$claimed_commit^{commit}" 2>/dev/null; then
        bad "$name: the status line names a commit this tree does not hold" \
            "SPEC.md:$line says $claimed_commit, and \`git cat-file -e\` cannot find it"
        return
    fi
    if ! git -C "$root" merge-base --is-ancestor "$claimed_commit" HEAD 2>/dev/null; then
        bad "$name: the status line names a commit that is not in this branch" \
            "SPEC.md:$line says $claimed_commit, which is not an ancestor of HEAD"
        return
    fi
    ok "$name: checked at $claimed_commit, which this branch contains"

}

# compare <group> <kind> <what> <documented-file> <documented-lines> <truth-file>
compare() {
    group=$1; want_kind=$2; what=$3; docfile=$4; doclines=$5; truth=$6

    cut -f2 "$doclines" | tr -s ' \t' '\n' | grep -v '^$' | tr -d '`,;' | sort -u > "$work/doc-set.txt"
    listed=$(wc -l < "$work/doc-set.txt")
    if [ "$listed" -eq 0 ]; then
        bad "$group: no $what in the document" \
            "$docfile names no $what in the block this check reads"
        return
    fi

    missing=$(comm -23 "$truth" "$work/doc-set.txt")
    if [ -n "$missing" ]; then
        for w in $missing; do
            bad "$group: \`$w\` is a $what the compiler has and the document omits" \
                "$docfile does not list \`$w\`; the compiler answers for it: $(truth_sentence "$want_kind" "$w")"
        done
    fi

    while IFS= read -r w; do
        [ -n "$w" ] || continue
        grep -qxF "$w" "$truth" && continue
        at=$(awk -F'\t' -v w="$w" 'index($2, w) { print $1; exit }' "$doclines")
        bad "$group: \`$w\` is listed as a $what and the compiler does not have it" \
            "$docfile:${at:-?} names \`$w\`; the compiler answers: $(truth_sentence "$want_kind" "$w")"
    done < "$work/doc-set.txt"

    ok_count=$(comm -12 "$truth" "$work/doc-set.txt" | wc -l)
    ok "$group: $ok_count $what shared with the document, $(wc -l < "$truth") in the compiler"
}

prepare_doc_set() {
    kind=$1; heading=$2
    fenced_after "$spec" "$heading" > "$work/doc-$kind-lines.txt"
    cut -f2 "$work/doc-$kind-lines.txt" | tr -s ' \t' '\n' | grep -v '^$' | tr -d '`,;' |
        sort -u > "$work/doc-$kind.txt"
}

group_keywords() {
    name=keywords
    if ! wanted "$name"; then return; fi
    prepare_doc_set keyword "### Keywords"
    if [ ! -s "$work/doc-keyword-lines.txt" ]; then
        bad "$name: no keyword list" "SPEC.md has no fenced block after the exact line \`### Keywords\`"
        return
    fi
    truth=$(truth_set keyword)
    compare "$name" keyword keyword "$spec" "$work/doc-keyword-lines.txt" "$truth"
}

group_types() {
    name=types
    if ! wanted "$name"; then return; fi
    prepare_doc_set type "### Primitive types"
    if [ ! -s "$work/doc-type-lines.txt" ]; then
        bad "$name: no type list" "SPEC.md has no fenced block after the exact line \`### Primitive types\`"
        return
    fi
    truth=$(truth_set type)
    compare "$name" type "type name" "$spec" "$work/doc-type-lines.txt" "$truth"
    # The ten numeric type names and `char` are the language's contract; each
    # must be a type the checker accepts, named here rather than left to the
    # pool, so a table edit that drops one cannot slip through unprobed.
    for want_ty in i8 u8 i16 u16 i32 u32 i64 u64 f64 char; do
        if [ "$(probe type "$want_ty")" != yes ]; then
            bad "$name: \`$want_ty\` is not accepted as a type" \
                "the compiler answered: $(truth_sentence type "$want_ty")"
        else
            ok "$name: \`$want_ty\` is accepted as a type"
        fi
    done
    # There is no f32, and `number` is no longer an alias for a width: a type
    # the compiler accepted here would violate the width table silently.
    for wrong_ty in f32 number; do
        if [ "$(probe type "$wrong_ty")" = yes ]; then
            bad "$name: \`$wrong_ty\` is accepted as a type" \
                "the compiler answered: $(truth_sentence type "$wrong_ty"); this tree names widths and f64, never $wrong_ty"
        else
            ok "$name: \`$wrong_ty\` is not a type"
        fi
    done
}

group_flags() {
    name=flags
    if ! wanted "$name"; then return; fi
    table_after "$spec" "### Flags" > "$work/doc-flags.txt"
    if [ ! -s "$work/doc-flags.txt" ]; then
        bad "$name: no flag table" "SPEC.md has no table after the exact line \`### Flags\`"
        return
    fi
    cut -f2 "$work/doc-flags.txt" | tr -d '`' |
        grep -oE -- '-{1,2}[A-Za-z][A-Za-z0-9-]*' | sort -u > "$work/doc-flags-set.txt"

    "$tandem" --help > "$work/help.txt" 2>&1
    awk '/^Options$/ { f = 1; next } /^$/ { f = 0 } f' "$work/help.txt" |
        grep -E '^ +-' > "$work/help-options.txt"
    if [ ! -s "$work/help-options.txt" ]; then
        bad "$name: \`tandem --help\` printed no options section" \
            "the help text has no line \`Options\` followed by flags, which this check needs to read"
        return
    fi
    : > "$work/help-flags-set.txt"
    while IFS= read -r l; do
        # `-O0 .. -O3` is four flags written once; expand the range so the
        # document may name any of them.
        if printf '%s\n' "$l" | grep -q '\.\.'; then
            lo=$(printf '%s\n' "$l" | grep -oE '\-O[0-9]' | head -1)
            hi=$(printf '%s\n' "$l" | grep -oE '\-O[0-9]' | tail -1)
            n=${lo#-O}; top=${hi#-O}
            while [ "$n" -le "$top" ]; do printf '%s\n' "-O$n" >> "$work/help-flags-set.txt"; n=$((n + 1)); done
            continue
        fi
        # A flag sits at the start of the line; `-h, --help` is two of them. The
        # description after them is not read, because it can hold a flag-shaped
        # word ("default: -O3") that is not this line's flag.
        printf '%s\n' "$l" | awk '{
            n = 0
            for (i = 1; i <= NF; i++) {
                t = $i
                gsub(/,/, "", t)
                if (t ~ /^-{1,2}[A-Za-z][A-Za-z0-9-]*$/) { print t; n++ } else if (n > 0) { exit }
            }
        }' >> "$work/help-flags-set.txt"
    done < "$work/help-options.txt"
    sort -u "$work/help-flags-set.txt" -o "$work/help-flags-set.txt"

    while IFS= read -r f; do
        [ -n "$f" ] || continue
        at=$(grep -n -F -- "\`$f" "$spec" | head -1 | cut -d: -f1)
        if grep -qxF -- "$f" "$work/help-flags-set.txt"; then
            ok "flags: $f is in --help and in SPEC.md:$at"
        else
            bad "flags: \`$f\` is documented and \`tandem --help\` does not print it" \
                "SPEC.md:$at names $f; the help text lists: $(tr '\n' ' ' < "$work/help-flags-set.txt")"
        fi
    done < "$work/doc-flags-set.txt"

    while IFS= read -r f; do
        [ -n "$f" ] || continue
        grep -qxF -- "$f" "$work/doc-flags-set.txt" && continue
        bad "flags: \`$f\` is printed by \`tandem --help\` and README.md does not document it" \
            "the help text lists $f; add it to the table under \`### Flags\` in README.md"
    done < "$work/help-flags-set.txt"
}

# ---- the documents' own blocks -------------------------------------------

# Every ```tandem fence in a file: "<file>\t<first line>\t<block number>".
blocks_in() {
    awk -v f="$1" '
        /^```tandem-refused/ { inb = 1; kind = "refused"; start = NR + 1; n++; next }
        /^```tandem/ { inb = 1; kind = "compile"; start = NR + 1; n++; next }
        inb && /^```[ \t]*$/ { inb = 0; printf "%s\t%d\t%d\t%s\n", f, start, n, kind; next }
    ' "$1"
}

group_blocks() {
    name=blocks
    if ! wanted "$name"; then return; fi

    files=$(printf '%s\n' "$spec" "$readme"; ls "$root"/docs/*.md 2>/dev/null)
    total=0; compiled=0; fragments=0; schematic=0; refused=0
    for f in $files; do
        [ -f "$f" ] || continue
        rel=${f#"$root"/}
        while IFS=$'\t' read -r file start n kind; do
            [ -n "$file" ] || continue
            total=$((total + 1))
            awk -v s="$start" 'NR >= s { if (/^```/) exit; print }' "$file" > "$work/block.tdm"
            out=$("$tandem" check "$work/block.tdm" 2>&1)
            if [ "$kind" = refused ]; then
                if [ -n "$out" ]; then
                    refused=$((refused + 1))
                else
                    bad "$name: $rel:$start is marked refused and compiles" \
                        "$rel:$start carries a \`\`\`tandem-refused fence, and \`tandem check\` accepted it with no diagnostic -- the document claims a refusal the compiler does not perform"
                fi
                continue
            fi
            if [ -z "$out" ]; then
                compiled=$((compiled + 1))
                continue
            fi
            label="$rel:$start (tandem block $n)"
            # A block that reaches for `this` or `super` is a document that
            # shows a receiver form this compiler does not have. It is never a
            # fragment: the prose around it cannot supply a name the language
            # removed, so this fails even when it is the only diagnostic.
            if printf '%s\n' "$out" | grep -qiE "undefined variable '(this|super)'|'this' is not a keyword"; then
                first=$(printf '%s\n' "$out" | grep -iE "undefined variable '(this|super)'|'this' is not a keyword" | head -1 | sed "s#$work/block.tdm#$rel:$start#")
                bad "$name: $label uses a name this compiler does not have" \
                    "$first -- a method reaches its receiver through its declared parameter, not \`this\`"
                continue
            fi
            # Two shapes of block cannot be a whole program by nature: a
            # fragment whose names the prose supplies, and a block that imports
            # a file the reader is expected to have. Both are counted, and
            # neither excuses any other diagnostic.
            other=$(printf '%s\n' "$out" | grep -v 'Undefined variable' || true)
            if [ -z "$other" ]; then
                fragments=$((fragments + 1))
                continue
            fi
            other=$(printf '%s\n' "$other" | grep -v 'Cannot find module' || true)
            if [ -z "$other" ]; then
                schematic=$((schematic + 1))
                continue
            fi
            first=$(printf '%s\n' "$other" | head -1 | sed "s#$work/block.tdm#$rel:$start#")
            bad "$name: $label does not compile" "$first"
        done <<EOF
$(blocks_in "$f")
EOF
    done

    ok "$name: $total blocks in the documents -- $compiled whole programs compile, $fragments fragments fail only on names the prose supplies, $schematic import a module the reader supplies, $refused are refused as shown"
}


group_tiers() {
    name=tiers
    if ! wanted "$name"; then return; fi

    generated=$work/module-tiers.txt
    if ! bash "$root/tools/module-tiers.sh" > "$generated" 2> "$work/module-tiers.err"; then
        bad "$name: every module declares its tier" "$(head -3 "$work/module-tiers.err")"
        return
    fi
    awk '/<!-- module-tiers:start -->/ { inb = 1; next } /<!-- module-tiers:end -->/ { inb = 0; next } inb { print }' \
        "$root/docs/no-std.md" > "$work/doc-module-tiers.txt"
    if cmp -s "$generated" "$work/doc-module-tiers.txt"; then
        ok "$name: docs/no-std.md lists every module's declared tier"
    else
        first=$(diff -u "$work/doc-module-tiers.txt" "$generated" | sed -n '3p')
        bad "$name: docs/no-std.md lists every module's declared tier" "table drift: $first -- regenerate with tools/module-tiers.sh"
    fi
}

group_stages() {
    name=stages
    if ! wanted "$name"; then return; fi

    doc=$root/docs/without-llvm.md
    if [ ! -f "$doc" ]; then
        bad "$name: no v5 plan" "docs/without-llvm.md is missing"
        return
    fi

    rows=$work/stage-rows.txt
    awk -F'|' '
        /^\| S[0-9]/ {
            gsub(/^[ \t]+|[ \t]+$/, "", $2)
            gsub(/^[ \t]+|[ \t]+$/, "", $5)
            printf "%s\t%s\t%s %s\n", $2, $5, $3, $4
        }
    ' "$doc" > "$rows"

    if [ ! -s "$rows" ]; then
        bad "$name: no stage table" \
            "docs/without-llvm.md has no row starting \`| S<number>\`; the status column cannot be read"
        return
    fi

    "$tandem" --help > "$work/help.txt" 2>&1 || :

    total=0
    landed=0
    commands=0
    while IFS=$(printf '\t') read -r stage status text; do
        total=$((total + 1))
        case "$status" in
            "not started") continue ;;
            "in flight"|"in flight — "*) continue ;;
            landed*) ;;
            *)
                bad "$name: $stage has status \"$status\"" \
                    "docs/without-llvm.md's stage table allows \`not started\`, \`in flight\` or \`landed <PR>@<sha>\`"
                continue
                ;;
        esac
        landed=$((landed + 1))

        # The files the row promises must be in the tree. A stage that reads
        # landed while its named source file is absent is a tick without the
        # work behind it.
        for tok in $(printf '%s\n' "$text" | grep -oE '`[A-Za-z0-9_./-]+`' | tr -d '`' | sort -u); do
            case "$tok" in
                */*.c|*/*.h|*/*.sh|*.tdm)
                    if [ ! -e "$root/$tok" ]; then
                        bad "$name: $stage is marked landed and names \`$tok\`, which this tree does not hold" \
                            "docs/without-llvm.md stage table says \"$status\" for $stage; \`$tok\` is not in the checkout"
                    fi
                    ;;
            esac
        done

        # A command the row promises must be one the compiler prints in --help.
        for cmd in $(printf '%s\n' "$text" | grep -oE '`tandem [a-z][a-z0-9-]*' | sed 's/^`tandem //' | sort -u); do
            commands=$((commands + 1))
            if ! grep -qE "^  $cmd( |$)" "$work/help.txt"; then
                bad "$name: $stage is marked landed and names \`tandem $cmd\`, which --help does not print" \
                    "\`tandem --help\` lists no command \`$cmd\`; the stage row promises it"
            fi
        done
    done < "$rows"

    ok "$name: $total stages, $landed landed, $commands landed commands checked against --help"
}

for g in $known_groups; do
    "group_$g"
done

printf '\n%d ok, %d failed, %d skipped\n' "$pass" "$fail" "$skip"
[ "$fail" -eq 0 ]
