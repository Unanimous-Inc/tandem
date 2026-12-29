#!/usr/bin/env python3
"""Peak RSS of the streaming extract against the whole-archive path.

The streaming reader opens the archive on disk, reads its header, trailer and
index, then each block record as it is decoded. The whole-archive path loads
the archive into a string first and calls crush.extractTo. This builds a
33 MiB input, writes its archive with the streaming writer, extracts it both
ways, and reports wait4's ru_maxrss for each child.

    python3 bench/crush/extract_memory.py --tandem bin/tandem --size 33554432
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time

BLOCK = 256 * 1024

WRITE_SRC = """\
crush.compressFile(argv[0], argv[1]);
"""

WHOLE_SRC = """\
const blob = fs.readFileSync(argv[0]);
print(String(crush.extractTo(blob, argv[1])));
"""

STREAM_SRC = """\
print(String(crush.extractFiles(argv[0], argv[1])));
"""


def make_input(path, size):
    # A fixed-seed byte stream: every block differs, so the archive has to
    # carry all of it and the whole-archive path really pays for the size. The
    # bytes are written by a child so the parent stays small: a child forked
    # from this script inherits its footprint, and wait4 reports that too.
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


def build(tandem, name, src, tmp):
    script = os.path.join(tmp, name + ".tdm")
    with open(script, "w") as f:
        f.write(src)
    out = os.path.join(tmp, name)
    subprocess.run([tandem, "build", "-o", out, script], check=True)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tandem", default="bin/tandem")
    ap.add_argument("--size", type=int, default=32 * 1024 * 1024)
    ap.add_argument("--dir", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    tmp = args.dir or tempfile.mkdtemp(prefix="tandem-crush-extract-memory-")
    os.makedirs(tmp, exist_ok=True)
    src = os.path.join(tmp, "input.bin")
    size = make_input(src, args.size)
    arc = os.path.join(tmp, "input.cr")
    write = build(args.tandem, "write", WRITE_SRC, tmp)
    whole = build(args.tandem, "whole", WHOLE_SRC, tmp)
    stream = build(args.tandem, "stream", STREAM_SRC, tmp)

    run_peak([write, src, arc])
    arch = os.path.getsize(arc)
    print("archive %s: %d bytes from %d-byte input (%d blocks of %d)"
          % (arc, arch, size, (size + BLOCK - 1) // BLOCK, BLOCK))

    for label, prog in (("whole-archive", whole), ("streaming", stream)):
        out = os.path.join(tmp, "out-" + label)
        shutil.rmtree(out, ignore_errors=True)
        peak_kib, secs = run_peak([prog, arc, out])
        got = os.path.getsize(os.path.join(out, "input.bin"))
        if got != size:
            raise SystemExit("%s extracted %d bytes, wanted %d" % (label, got, size))
        print("%-13s peak %8d KiB  %6.2f s  extracted %d bytes"
              % (label, peak_kib, secs, got))

    if not args.keep:
        shutil.rmtree(tmp, ignore_errors=True)
        print("removed", tmp)
    else:
        print("kept", tmp)


if __name__ == "__main__":
    main()
