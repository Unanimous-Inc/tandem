#!/usr/bin/env bash
# Build the corpus if it is missing, time the tandem runtime, and time the
# reference CLI, gzip and zstd when they are on the box. Prints one table.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
corpus=bench/crush/corpus
[ -f "$corpus/mixed.bin" ] || python3 bench/crush/make_corpus.py "$corpus"

tandem=${TANDEM:-$root/bin/tandem}
TANDEM_CC=${TANDEM_CC:-clang-23}
echo "== crush runtime (Date.now ms)"
TANDEM_CC=$TANDEM_CC "$tandem" run bench/crush/bench.tdm

cli=${CRUSH_CLI:-$HOME/.capy/work/rustref/target/release/crush}
python3 - "$corpus" "$cli" <<'PY'
import os, shutil, statistics, subprocess, sys, time
corpus, cli = sys.argv[1], sys.argv[2]
files = ["mixed.bin", "repo.tar"]

def wall(cmd, quiet=True):
    t = time.perf_counter()
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL if quiet else None,
                   stderr=subprocess.DEVNULL if quiet else None)
    return round((time.perf_counter() - t) * 1000)

for name in files:
    path = os.path.join(corpus, name)
    size = os.path.getsize(path)
    print(f"== {name} {size} bytes")
    for label, cmd in [
        ("gzip -6", ["bash", "-c", f"gzip -6 -c {path} > /tmp/crush_bench.gz"]),
        ("zstd -3", ["bash", "-c", f"zstd -3 -q -c {path} > /tmp/crush_bench.zst"]),
    ]:
        c = wall(cmd)
        arc = "/tmp/crush_bench.gz" if label.startswith("gzip") else "/tmp/crush_bench.zst"
        d = wall(["bash", "-c", f"{'gzip -d' if label.startswith('gzip') else 'zstd -d'} -q -c {arc} > /dev/null"])
        print(f"{label}: archive {os.path.getsize(arc)} B, compress {c} ms, decompress {d} ms")
    if os.path.exists(cli):
        out = "/tmp/crush_bench_cli.cr"
        c = wall([cli, "a", path, "-o", out, "-f", "-j", "1", "-q"])
        shutil.rmtree("/tmp/crush_bench_cli_x", ignore_errors=True)
        os.makedirs("/tmp/crush_bench_cli_x")
        d = wall([cli, "x", out, "-o", "/tmp/crush_bench_cli_x", "-f"])
        print(f"crush CLI: archive {os.path.getsize(out)} B, compress {c} ms, decompress {d} ms")
PY
