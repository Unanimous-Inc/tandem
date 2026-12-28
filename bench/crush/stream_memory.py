#!/usr/bin/env python3
"""Peak RSS of the streaming crush writer against the whole-file path.

The streaming writer reads a file one 256 KiB block at a time; the whole-file
path holds the input, the output and the archive in RAM at once. This builds a
large file (default 128 MiB, 512 blocks), runs one Tandem program per path,
and reports the child's ru_maxrss as read by wait4.

    python3 bench/crush/stream_memory.py --tandem bin/tandem --size 134217728
"""

import argparse
import os
import subprocess
import sys
import tempfile
import time

BLOCK = 256 * 1024

WHOLE_SRC = """\
fs.writeFileSync(argv[1], crush.compress(fs.readFileSync(argv[0])));
"""

STREAM_SRC = """\
crush.compressFile(argv[0], argv[1]);
"""


def make_input(path, size):
    # Deterministic LCG bytes: incompressible enough that the BWT gate never
    # fires, so the measurement is about memory, not compressor speed.
    buf = bytearray(65536)
    x = 123456789
    for i in range(len(buf)):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        buf[i] = (x >> 16) & 0xFF
    with open(path, "wb") as f:
        left = size
        step = 0
        while left:
            piece = buf[step % len(buf) :] + buf[: step % len(buf)] if step else buf
            piece = bytes(piece)
            f.write(piece[:left])
            left -= min(left, len(piece))
            step += 1
    return os.path.getsize(path)


def run_peak(cmd):
    start = time.monotonic()
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    _, status, ru = os.wait4(proc.pid, 0)
    err = proc.stderr.read().decode(errors="replace")
    proc.stderr.close()
    elapsed = time.monotonic() - start
    if status != 0:
        raise SystemExit("failed (%d): %s %s" % (status, " ".join(cmd), err.strip()))
    return ru.ru_maxrss, elapsed


def build(tandem, src, out, tmp):
    script = os.path.join(tmp, os.path.basename(out) + ".tdm")
    with open(script, "w") as f:
        f.write(src)
    subprocess.run([tandem, "build", "-o", out, script], check=True)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tandem", default="bin/tandem")
    ap.add_argument("--size", type=int, default=128 * 1024 * 1024)
    ap.add_argument("--dir", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    tmp = args.dir or tempfile.mkdtemp(prefix="tandem-crush-memory-")
    os.makedirs(tmp, exist_ok=True)
    src = os.path.join(tmp, "input.bin")
    size = make_input(src, args.size)
    print("input %s: %d bytes, %d blocks of %d" % (src, size, (size + BLOCK - 1) // BLOCK, BLOCK))

    whole = build(args.tandem, WHOLE_SRC, os.path.join(tmp, "whole"), tmp)
    stream = build(args.tandem, STREAM_SRC, os.path.join(tmp, "stream"), tmp)

    rows = []
    for label, prog in (("whole-file", whole), ("streaming", stream)):
        out = os.path.join(tmp, label + ".cr")
        peak_kib, secs = run_peak([prog, src, out])
        arch = os.path.getsize(out)
        rows.append((label, peak_kib, secs, arch))
        print("%-10s peak %8d KiB  %6.2f s  archive %d bytes" % (label, peak_kib, secs, arch))

    if not args.keep:
        for name in os.listdir(tmp):
            os.unlink(os.path.join(tmp, name))
        os.rmdir(tmp)
        print("removed", tmp)
    else:
        print("kept", tmp)


if __name__ == "__main__":
    main()
