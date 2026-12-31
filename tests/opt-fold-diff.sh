#!/usr/bin/env bash
# Differential test for the IR constant-folding pass (compiler/opt_fold.c).
#
# Every case in tests/cases is compiled twice through the own backend -- once
# with no IR pass (TANDEM_OPT_PASSES=none), once with the fold pass alone
# (TANDEM_OPT_PASSES=fold) -- and the two compile results and program outcomes
# must agree: same compile verdict, same exit status, same stdout, same stderr.
# The unoptimized run is the reference, so a case the own backend already
# rejects must reject identically on both sides.
#
#   ./tests/opt-fold-diff.sh                 every case
#   ./tests/opt-fold-diff.sh FILE...         selected cases
#
# Runs one case at a time unless OPT_FOLD_JOBS is set (keep it at or below 2).

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "opt-fold-diff: build the compiler first (make)" >&2
    exit 2
fi

CASE_TIMEOUT=60
pass=0
fail=0
skip=0
failed=()

now_ms() {
    local t
    t=$(date +%s%N 2>/dev/null)
    case $t in
        ''|*[!0-9]*) printf '%s000' "$(date +%s)" ;;
        *) printf '%s' "$((t / 1000000))" ;;
    esac
}

# Compiles one source into $3 in the mode named by $4 (off|on), and writes the
# compiler's stdout/stderr to $5/$6. Exits with the compiler's own status.
compile_one() {
    local file=$1 out=$2 errout=$3 mode=$4
    if [ "$mode" = on ]; then
        env TANDEM_BACKEND=own TANDEM_OPT_PASSES=fold "$tandem" build "$file" -o "$out" -O1 \
            >/dev/null 2>"$errout"
    else
        env TANDEM_BACKEND=own TANDEM_OPT_PASSES=none "$tandem" build "$file" -o "$out" -O1 \
            >/dev/null 2>"$errout"
    fi
}

run_prog() {
    local bin=$1 out=$2 err=$3 limit=$4 envs=$5 stdin=$6
    if [ -n "$envs" ]; then
        ( cd "$root" && exec timeout --foreground --kill-after=2 -s TERM "$limit" \
            env $envs "$bin" ) >"$out" 2>"$err" <"$stdin"
    else
        ( cd "$root" && exec timeout --foreground --kill-after=2 -s TERM "$limit" \
            "$bin" ) >"$out" 2>"$err" <"$stdin"
    fi
}

one_case() {
    local file=$1
    local name work started limit envs stdin
    name=$(basename "$file" .tdm)
    work=$(mktemp -d)
    limit=$(sed -n 's|^//! timeout: ||p' "$file" | head -n 1)
    limit=${limit:-$CASE_TIMEOUT}
    envs=$(sed -n 's|^//! env: ||p' "$file" | head -n 1)
    envs=${envs//\$ROOT/$root}
    stdin=/dev/null
    if [ -n "$(sed -n 's|^//! stdin: ||p' "$file" | head -n 1)" ]; then
        sed -n 's|^//! stdin: ||p' "$file" | head -n 1 | printf '%b' "$(cat)" >"$work/stdin"
        stdin=$work/stdin
    fi

    local built_off=0 built_on=0
    if compile_one "$file" "$work/a" "$work/a.build.err" off; then built_off=1; fi
    if compile_one "$file" "$work/b" "$work/b.build.err" on; then built_on=1; fi

    local why=""
    if [ "$built_off" != "$built_on" ]; then
        why="compile verdict differs (off=$built_off on=$built_on)"
    elif [ "$built_off" = 0 ]; then
        if ! cmp -s "$work/a.build.err" "$work/b.build.err"; then
            why="compiler error text differs"
        fi
    else
        local rc_off rc_on
        run_prog "$work/a" "$work/a.out" "$work/a.err" "$limit" "$envs" "$stdin"; rc_off=$?
        run_prog "$work/b" "$work/b.out" "$work/b.err" "$limit" "$envs" "$stdin"; rc_on=$?
        if [ "$rc_off" != "$rc_on" ]; then
            why="exit status differs (off=$rc_off on=$rc_on)"
        elif ! cmp -s "$work/a.out" "$work/b.out"; then
            why="stdout differs"
        elif ! cmp -s "$work/a.err" "$work/b.err"; then
            why="stderr differs"
        fi
    fi

    if [ -z "$why" ]; then
        printf 'ok    %s\n' "$name"
        rm -rf "$work"
        return 0
    fi
    printf 'FAIL  %s\n        %s\n' "$name" "$why"
    if [ -f "$work/a.out" ] && ! cmp -s "$work/a.out" "$work/b.out"; then
        printf '        off stdout: %s\n' "$(head -c 200 "$work/a.out" | tr '\n' ' ')"
        printf '        on  stdout: %s\n' "$(head -c 200 "$work/b.out" | tr '\n' ' ')"
    fi
    if [ -f "$work/a.err" ] && ! cmp -s "$work/a.err" "$work/b.err"; then
        printf '        off stderr: %s\n' "$(head -c 200 "$work/a.err" | tr '\n' ' ')"
        printf '        on  stderr: %s\n' "$(head -c 200 "$work/b.err" | tr '\n' ' ')"
    fi
    if [ "$built_off" != "$built_on" ]; then
        printf '        off build: %s\n' "$(head -c 200 "$work/a.build.err" | tr '\n' ' ')"
        printf '        on  build: %s\n' "$(head -c 200 "$work/b.build.err" | tr '\n' ' ')"
    fi
    rm -rf "$work"
    return 1
}

if [ $# -gt 0 ]; then
    files=("$@")
else
    files=("$here"/cases/*.tdm)
fi

for f in "${files[@]}"; do
    if one_case "$f"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        failed+=("$(basename "$f" .tdm)")
    fi
done

printf '\n%d/%d agree' "$pass" "$((pass + fail))"
if [ "$fail" -gt 0 ]; then
    printf '; %d diverge:\n' "$fail"
    printf '  %s\n' "${failed[@]}"
    exit 1
fi
printf '\n'
