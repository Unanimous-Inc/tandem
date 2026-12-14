#!/usr/bin/env bash
# Driver for tests/pool_test.c, one process per case because the pool reads
# its environment once at init.
#
#   ./tests/pool-tests.sh          normal build
#   TSAN=1 ./tests/pool-tests.sh   ThreadSanitizer build

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

if [ "${TSAN:-0}" = 1 ]; then
    cflags="-O1 -g -fsanitize=thread -fno-omit-frame-pointer"
else
    cflags="-O2 -g"
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
# guard.c is here because pool.c installs the stack-overflow guard on every
# worker thread it starts; these tests run the real one.
$cc $cflags -std=c11 -Wall -Wextra -pthread -I "$root/runtime" \
    -o "$tmp/pool_test" "$here/pool_test.c" "$root/runtime/pool.c" \
    "$root/runtime/guard.c" || exit 1

fail=0
run_case() {
    local mode=$1
    shift
    if env "$@" "$tmp/pool_test" "$mode"; then
        :
    else
        echo "FAIL  $mode ($*)" >&2
        fail=1
    fi
}

run_case serial TANDEM_WORKERS=1
run_case cap TANDEM_WORKERS=2
run_case backpressure TANDEM_WORKERS=1
run_case shrink TANDEM_WORKERS=4

exit $fail
