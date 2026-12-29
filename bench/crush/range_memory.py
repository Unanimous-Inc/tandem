#!/usr/bin/env python3
"""Bytes read and peak RSS of a ranged read against extracting the file.

A range read decodes only the blocks that cover the requested bytes, straight
from the archive on disk. This builds a 33 MiB input, writes a full-size
archive with the streaming writer, then runs one child that extracts the whole
file and one child that reads a 4 KiB range in the middle. Peak RSS comes from
wait4's ru_maxrss; bytes read come from strace's read() returns on the archive
file itself (so the dynamic loader's and libc's reads do not count).

    python3 bench/crush/range_memory.py --tandem bin/tandem --size 33554432
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

BLOCK = 256 * 1024

WRITE_SRC = """\
crush.compressFile(argv[0], argv[1]);
"""

EXTRACT_SRC = """\
print(String(crush.extractFiles(argv[0], argv[1])));
"""

RANGE_SRC = """\
const data = crush.readRange(argv[0], Number(argv[1]), Number(argv[2]));
fs.writeFileSync(argv[3], data);
print(String(fs.statSync(argv[3]).size));
"""


def make_input(path, size):
    code = (
        "import random, sys\n"
        "r = random.Random(123456789)\n"
        "left = int(sys.argv[2])\n"
        "with open(sys.argv[1], 'wb') as f:\n"
        "    while left:\n"
        "        b = r.randbytes(min(left, 1 << 20))\n"
        "        f.write(b); left -= len(b)\n"
    )
    subprocess.run([sys.executable, "-c", code, path, str(size)], check=True)
    return os.path.getsize(path)


def build(tandem, name, src, tmp):
    script = os.path.join(tmp, name + ".tdm")
    with open(script, "w") as f:
        f.write(src)
    out = os.path.join(tmp, name)
    subprocess.run([tandem, "build", "-o", out, script], check=True)
    return out


def run_measured(cmd, archive, trace):
    have_strace = shutil.which("strace") is not None
    full = cmd
    if have_strace:
        full = ["strace", "-f", "-yy", "-e", "trace=read,pread64", "-o", trace] + cmd
    start = time.monotonic()
    proc = subprocess.Popen(full, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    _, status, ru = os.wait4(proc.pid, 0)
    err = proc.stderr.read().decode(errors="replace")
    proc.stderr.close()
    elapsed = time.monotonic() - start
    if status != 0:
        raise SystemExit("failed (%d): %s %s" % (status, " ".join(cmd), err.strip()))
    nbytes = None
    if have_strace:
        nbytes = 0
        with open(trace, errors="replace") as f:
            for line in f:
                if "read(" not in line and "pread64(" not in line:
                    continue
                if archive not in line:
                    continue
                m = re.search(r"=\s*(\d+)\s*$", line)
                if m:
                    nbytes += int(m.group(1))
    return ru.ru_maxrss, elapsed, nbytes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tandem", default="bin/tandem")
    ap.add_argument("--size", type=int, default=32 * 1024 * 1024)
    ap.add_argument("--range", type=int, default=4096)
    ap.add_argument("--dir", default=None)
    ap.add_argument("--bin-dir", default=None, help="keep built programs here")
    ap.add_argument("--build-only", action="store_true", help="build the three programs and exit")
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    tmp = args.dir or tempfile.mkdtemp(prefix="tandem-crush-range-memory-")
    os.makedirs(tmp, exist_ok=True)
    bindir = args.bin_dir or tmp
    os.makedirs(bindir, exist_ok=True)

    def prog(name, source):
        path = os.path.join(bindir, name)
        if args.bin_dir and os.path.exists(path):
            return path
        return build(args.tandem, name, source, bindir)

    write = prog("write", WRITE_SRC)
    extract = prog("extract", EXTRACT_SRC)
    ranged = prog("range", RANGE_SRC)
    if args.build_only:
        print("built", write, extract, ranged)
        return

    src = os.path.join(tmp, "input.bin")
    size = make_input(src, args.size)
    arc = os.path.join(tmp, "input.cr")

    subprocess.run([write, src, arc], check=True)
    arch = os.path.getsize(arc)
    off = size // 2
    print("archive %s: %d bytes from %d-byte input (%d blocks of %d)"
          % (arc, arch, size, (size + BLOCK - 1) // BLOCK, BLOCK))

    out = os.path.join(tmp, "out-extract")
    shutil.rmtree(out, ignore_errors=True)
    peak, secs, nread = run_measured([extract, arc, out], arc, os.path.join(tmp, "trace-extract"))
    got = os.path.getsize(os.path.join(out, "input.bin"))
    if got != size:
        raise SystemExit("extract wrote %d bytes, wanted %d" % (got, size))
    print("%-12s peak %8d KiB  %6.3f s  read %s bytes  (whole file, %d bytes)"
          % ("extract", peak, secs, nread, got))

    out_range = os.path.join(tmp, "range.bin")
    peak, secs, nread = run_measured(
        [ranged, arc, str(off), str(args.range), out_range], arc, os.path.join(tmp, "trace-range"))
    got = os.path.getsize(out_range)
    if got != args.range:
        raise SystemExit("range read %d bytes, wanted %d" % (got, args.range))
    print("%-12s peak %8d KiB  %6.3f s  read %s bytes  (%d bytes at offset %d)"
          % ("range", peak, secs, nread, got, off))

    if not args.keep:
        shutil.rmtree(tmp, ignore_errors=True)
        print("removed", tmp)
    else:
        print("kept", tmp)


if __name__ == "__main__":
    main()
