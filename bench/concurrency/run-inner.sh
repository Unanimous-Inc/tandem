#!/usr/bin/env bash
# The body of run.sh, run under the heavy lock. Builds both sides, then the rows.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mode=${1:-all}

# The crew's clang-23, the same compiler the CI image uses. The `clang` on this
# box's PATH is a zig shim that reports 22.1.8, and the cached runtime IR it
# emits is refused by the system llvm-link (23.1.7), so tandem is pointed at the
# real 23 here rather than at whatever PATH resolves.
if [ -x "$HOME/.local/opt/tc/root/usr/bin/clang-23" ]; then
    export TANDEM_CC=${TANDEM_CC:-$HOME/.local/opt/tc/root/usr/bin/clang-23}
    export LD_LIBRARY_PATH=${LD_LIBRARY_PATH:-$HOME/.local/opt/tc/root/usr/lib}
fi

if [ ! -x "$root/bin/tandem" ]; then
    echo "building the tandem compiler (make -j2)"
    ( cd "$root" && make -j2 >/tmp/conc-build-tandem.log 2>&1 ) || {
        echo "tandem build failed:" >&2
        tail -20 /tmp/conc-build-tandem.log >&2
        exit 1
    }
fi

echo "building the tokio side (cargo build --release -j2)"
( cd "$here/tokio-runner" && cargo build --release -j2 >/tmp/conc-build-tokio.log 2>&1 ) || {
    echo "tokio build failed:" >&2
    tail -20 /tmp/conc-build-tokio.log >&2
    exit 1
}

echo "building the tandem bench programs"
mkdir -p /tmp/conc-bench
for f in spawn timer timer-cost block cancel echo-server http-server; do
    if ! "$root/bin/tandem" build "$here/tandem/$f.tdm" -o "/tmp/conc-bench/$f" \
            >/tmp/conc-bench/$f.build.log 2>&1; then
        echo "tandem build $f failed:" >&2
        tail -5 /tmp/conc-bench/$f.build.log >&2
        exit 1
    fi
done

case "$mode" in
    all)
        python3 "$here/run.py" micro
        python3 "$here/run.py" io
        python3 "$here/run.py" report
        ;;
    *) python3 "$here/run.py" "$mode" ;;
esac
