#!/usr/bin/env bash
# Builds the two plugin libraries, makes one that lies about its runtime
# version, and runs the host program against them.
#
#   ./examples/plugins/run.sh

set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "examples: build the compiler first (make)" >&2
    exit 2
fi

mkdir -p "$here/plugins" "$here/vendor/mathx/lib"
"$tandem" build --shared "$here/greet.tdm" -o "$here/plugins/greet.so"
"$tandem" build --shared "$here/mathx.tdm" -o "$here/vendor/mathx/lib/mathx.so"

# A library whose manifest claims another runtime version: the same bytes with
# the digits in its manifest replaced. The loader reads that manifest from the
# file before it loads anything, so the lie is caught before its code runs.
python3 - "$here/plugins/greet.so" "$here/plugins/liar.so" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
raw = open(src, 'rb').read()
marker = b'runtime '
at = raw.find(marker)
assert at >= 0, "no runtime version in the manifest"
i = at + len(marker)
end = raw.find(b'\n', i)
ver = bytearray(raw[i:end])
for k in range(len(ver)):
    if 48 <= ver[k] <= 57:
        ver[k] = ord('9')
open(dst, 'wb').write(raw[:i] + bytes(ver) + raw[end:])
PY

echo "--- tandem exports plugins/greet.so ---"
"$tandem" exports "$here/plugins/greet.so"
echo "--- host ---"
cd "$here"
"$tandem" run host.tdm
