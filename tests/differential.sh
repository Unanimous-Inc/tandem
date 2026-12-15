#!/usr/bin/env bash
# Differential suite: the same computation through Tandem and a reference.
#
#   ./tests/differential.sh              every case
#   ./tests/differential.sh FILE...      selected cases
#
# A case is `tests/differential/<name>.tdm` plus a reference program with the
# same stem: `<name>.js` (node) or `<name>.py` (python3). Both print the same
# labelled lines and the runner compares stdout byte for byte. Neither side is
# declared right: this suite answers "do these two agree", and a disagreement is
# recorded, not adjudicated.
#
#   //! ref: <file>          the reference program (default: .js then .py)
#
# Agreement cases need nothing else. When the two do not agree the case must
# carry `<name>.divergence`, which records the difference and stops it from
# drifting:
#
#   # why they disagree, in prose
#   === tandem
#   <the whole Tandem stdout>
#   === reference
#   <the whole reference stdout>
#
# A disagreement with no `.divergence` file fails the run: a new one is a
# finding someone has to write down, not something the suite can absorb. A
# recorded divergence also fails if either side's output changes, so an
# accidental change in either direction is visible instead of being masked by
# the recorded one.
#
# Numbers: cases are numbered from 920 up (tests/README.md lists the blocks).
# 920-949 is this suite's; the numbering is per suite and says nothing about
# tests/cases.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "differential: build the compiler first (make)" >&2
    exit 2
fi

for tool in node python3; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "differential: $tool is missing; the reference side cannot run" >&2
        exit 2
    }
done

run_case() {
    local file=$1 name work ref status detail rc
    name=$(basename "$file" .tdm)
    work=$(mktemp -d)
    status=ok
    detail=""

    ref=$(sed -n 's|^//! ref: ||p' "$file" | head -n 1)
    if [ -z "$ref" ]; then
        if [ -f "$here/differential/$name.js" ]; then
            ref=$here/differential/$name.js
        elif [ -f "$here/differential/$name.py" ]; then
            ref=$here/differential/$name.py
        fi
    fi

    case "$ref" in
        /*) : ;;
        *) [ -n "$ref" ] && ref="$here/differential/$ref" ;;
    esac

    if [ -z "$ref" ] || [ ! -f "$ref" ]; then
        printf '%s\t%s\t%s\n' fail "$name" "no reference program" >"$RESULTS/$name"
        rm -rf "$work"
        return
    fi

    if ! "$tandem" build "$file" -o "$work/prog" -O1 >"$work/build.out" 2>"$work/build.err"; then
        printf '%s\t%s\t%s\n' fail "$name" \
            "compile error: $(tr '\n' ' ' <"$work/build.err")" >"$RESULTS/$name"
        rm -rf "$work"
        return
    fi

    if ( cd "$root" && "$work/prog" >"$work/tandem.out" 2>"$work/tandem.err" ); then
        rc=0
    else
        rc=$?
    fi
    if [ "$rc" != 0 ]; then
        printf '%s\t%s\t%s\n' fail "$name" \
            "the Tandem program exited $rc: $(tr '\n' ' ' <"$work/tandem.err")" >"$RESULTS/$name"
        rm -rf "$work"
        return
    fi

    case "$ref" in
        *.js) ( cd "$here/differential" && node "$ref" >"$work/ref.out" 2>"$work/ref.err" ) ;;
        *.py) ( cd "$here/differential" && python3 "$ref" >"$work/ref.out" 2>"$work/ref.err" ) ;;
        *) status=fail; detail="unknown reference language: $ref" ;;
    esac

    if [ "$status" = ok ] && ! cmp -s "$work/tandem.out" "$work/ref.out"; then
        divergence="$here/differential/$name.divergence"
        if [ ! -f "$divergence" ]; then
            status=fail
            detail="the two disagree and no $name.divergence records it: $(diff -u "$work/ref.out" "$work/tandem.out" | sed -n '3,12p' | tr '\n' ' ')"
        else
            # The recorded difference must still be exactly this difference.
            awk '/^=== tandem$/{s=1;next} /^=== reference$/{s=0} s{print}' \
                "$divergence" >"$work/rec.tandem"
            awk '/^=== reference$/{s=1;next} s{print}' "$divergence" >"$work/rec.ref"
            if ! cmp -s "$work/tandem.out" "$work/rec.tandem"; then
                status=fail
                detail="the Tandem output changed from the recorded divergence: $(diff -u "$work/rec.tandem" "$work/tandem.out" | sed -n '3,10p' | tr '\n' ' ')"
            elif ! cmp -s "$work/ref.out" "$work/rec.ref"; then
                status=fail
                detail="the reference output changed from the recorded divergence: $(diff -u "$work/rec.ref" "$work/ref.out" | sed -n '3,10p' | tr '\n' ' ')"
            else
                detail="diverges, recorded"
            fi
        fi
    fi

    if [ "$status" = ok ] && [ -z "$detail" ]; then
        detail="agrees"
    fi

    printf '%s\t%s\t%s\n' "$status" "$name" "$detail" >"$RESULTS/$name"
    rm -rf "$work"
}

# --record <case>: write the case's .divergence file from the two outputs as
# they are now, with a TODO where the prose belongs. It is an authoring aid, not
# a way to make a case pass: the file it writes says TODO, and a person has to
# replace that with the reason before the suite is worth trusting.
if [ "${1:-}" = "--record" ]; then
    file=${2:?case file}
    name=$(basename "$file" .tdm)
    work=$(mktemp -d)
    "$tandem" build "$file" -o "$work/prog" -O1 >/dev/null 2>&1 || { echo "record: does not compile" >&2; exit 1; }
    ( cd "$root" && "$work/prog" ) >"$work/tandem.out" 2>/dev/null
    ref=$here/differential/$name.js
    [ -f "$ref" ] || ref=$here/differential/$name.py
    case "$ref" in
        *.js) ( cd "$here/differential" && node "$ref" ) >"$work/ref.out" 2>/dev/null ;;
        *.py) ( cd "$here/differential" && python3 "$ref" ) >"$work/ref.out" 2>/dev/null ;;
    esac
    {
        echo "# TODO: why the two disagree, and whether the difference is intended."
        echo "# Until this line is replaced the recorded difference is unexamined."
        echo "=== tandem"
        cat "$work/tandem.out"
        echo "=== reference"
        cat "$work/ref.out"
    } >"$here/differential/$name.divergence"
    rm -rf "$work"
    echo "recorded $name.divergence"
    exit 0
fi

if [ "${1:-}" = "--one" ]; then
    run_case "$2"
    exit 0
fi

export RESULTS
RESULTS=$(mktemp -d)
trap 'rm -rf "$RESULTS"' EXIT

if [ $# -gt 0 ]; then
    files=("$@")
else
    files=("$here"/differential/*.tdm)
fi

printf '%s\n' "${files[@]}" |
    xargs -P "${TANDEM_DIFF_JOBS:-2}" -I{} "$0" --one {}

pass=0
fail=0
for result in "$RESULTS"/*; do
    [ -e "$result" ] || continue
    status=$(cut -f1 "$result")
    name=$(cut -f2 "$result")
    detail=$(cut -f3- "$result")
    if [ "$status" = ok ]; then
        pass=$((pass + 1))
        printf 'ok    %s (%s)\n' "$name" "$detail"
    else
        fail=$((fail + 1))
        printf 'FAIL  %s\n        %s\n' "$name" "$detail"
    fi
done
printf '\n%d/%d passed\n' "$pass" "$((pass + fail))"
[ "$fail" = 0 ]
