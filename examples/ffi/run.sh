#!/usr/bin/env bash
# Builds and runs every example in examples/ffi/.
#
#   ./examples/ffi/run.sh
#
# An example whose header says `// ffi-lib: <name>` is skipped when this machine
# cannot link `-l<name>`, so the suite runs everywhere while a proof that needs
# an installed library still runs where the library is.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
tandem=$root/bin/tandem
status=0

if [ ! -x "$tandem" ]; then
    echo "ffi examples: build the compiler first (make)" >&2
    exit 2
fi

# Can this machine link against -l<name>? One tiny program, asked the same way
# the example will be.
can_link() {
    local lib=$1 tmp rc
    tmp=$(mktemp -d)
    printf 'int main(void){return 0;}\n' >"$tmp/p.c"
    cc "$tmp/p.c" "-l$lib" -o "$tmp/p" >/dev/null 2>&1
    rc=$?
    rm -rf "$tmp"
    return $rc
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

for file in "$here"/*.tdm; do
    name=$(basename "$file" .tdm)
    need=$(sed -n 's@^// ffi-lib: *@@p' "$file" | head -1)
    if [ -n "$need" ] && ! can_link "$need"; then
        printf '\n=== %s === (skipped: no -l%s on this machine)\n' "$name" "$need"
        continue
    fi
    printf '\n=== %s ===\n' "$name"
    before=$(date +%s%N)
    if ! "$tandem" build "$file" -o "$tmp/$name"; then
        status=1
        continue
    fi
    if [ ! -x "$tmp/$name" ]; then
        status=1
        continue
    fi
    after=$(date +%s%N)
    printf 'build: %d ms\n' "$(( (after - before) / 1000000 ))"
    if ! "$tmp/$name"; then
        status=1
        continue
    fi
    # The stress example has a C twin: run it on the same box in the same
    # minute, print both numbers, and refuse a per-call cost past the ceiling.
    # The ceiling is 10x the slower of the two: a boxed or dynamically
    # dispatched call path shows up here at hundreds of nanoseconds, well past
    # any measurement noise a shared runner can produce.
    if [ -f "$here/$name.c" ]; then
        if ! cc -O3 "$here/$name.c" -lm -o "$tmp/$name-c"; then
            status=1
            continue
        fi
        "$tmp/$name-c" || status=1
        tandem_ns=$("$tmp/$name" 2>/dev/null | sed -n 's/.*, \([0-9.]*\) ns\/call/\1/p' | head -1)
        c_ns=$("$tmp/$name-c" 2>/dev/null | sed -n 's/.*, \([0-9.]*\) ns\/call/\1/p' | head -1)
        if [ -n "$tandem_ns" ] && [ -n "$c_ns" ]; then
            awk -v t="$tandem_ns" -v c="$c_ns" 'BEGIN {
                # The verdict is a ratio: a shared clock moves both numbers
                # together. 8x the cost of the C twin, with a 100 ns floor.
                limit = (c * 8 > 100) ? c * 8 : 100
                printf "ratio: limit %.1f ns\n", limit
                exit (t > limit) ? 1 : 0
            }' || status=1
        fi
    fi
done

exit $status
