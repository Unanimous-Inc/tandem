#!/usr/bin/env python3
"""Peak RSS of the streaming JSON writer against JSON.stringify.

Both paths write about the requested number of bytes to /dev/null. The
stringify path builds the whole array of records and the whole JSON string in
memory first; the writer path builds one event at a time and hands each chunk
straight to the file descriptor.

    python3 bench/json/stream_memory.py --tandem bin/tandem --size 104857600
"""

import argparse
import os
import subprocess
import tempfile
import time

STREAM_SRC = """\
const target = Number(argv[1]);
const fd = fs.openSync("/dev/null", "w");
const payload = "a\\"b\\\\c\\n".repeat(8192);
const w = JSON.writer();
let written = 0;
let i = 0;
while (written < target) {
  let c = JSON.push(w, { type: "begin-object" });
  fs.writeSync(fd, c); written += c.length;
  c = JSON.push(w, { type: "key", value: "i" });
  fs.writeSync(fd, c); written += c.length;
  c = JSON.push(w, { type: "number", value: i });
  fs.writeSync(fd, c); written += c.length;
  c = JSON.push(w, { type: "key", value: "text" });
  fs.writeSync(fd, c); written += c.length;
  c = JSON.push(w, { type: "string", value: payload });
  fs.writeSync(fd, c); written += c.length;
  c = JSON.push(w, { type: "key", value: "ok" });
  fs.writeSync(fd, c); written += c.length;
  c = JSON.push(w, { type: "boolean", value: true });
  fs.writeSync(fd, c); written += c.length;
  c = JSON.push(w, { type: "end-object" });
  fs.writeSync(fd, c); written += c.length;
  c = JSON.push(w, { type: "document-end" });
  fs.writeSync(fd, c); written += c.length;
  i++;
}
fs.writeSync(fd, JSON.end(w));
JSON.close(w);
println(written.toString());
"""

WHOLE_SRC = """\
const target = Number(argv[1]);
const fd = fs.openSync("/dev/null", "w");
const payload = "a\\"b\\\\c\\n".repeat(8192);
const rows: any[] = [];
let approx = 0;
let i = 0;
while (approx < target) {
  rows.push({ i: i, text: payload + i.toString(), ok: true });
  approx += payload.length + 48;
  i++;
}
const text = JSON.stringify(rows);
fs.writeSync(fd, text);
println(text.length.toString());
"""


def run_peak(cmd):
    start = time.monotonic()
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out, err = proc.communicate()
    elapsed = time.monotonic() - start
    # communicate() has reaped the child, so read its rusage through wait4 on
    # the exit status we already hold via a second run is not possible; the
    # script re-execs the binary under os.wait4 instead.
    return proc.returncode, out.decode().strip(), err.decode(errors="replace"), elapsed


def run_peak_rusage(cmd):
    start = time.monotonic()
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out = proc.stdout.read()
    err = proc.stderr.read()
    proc.stdout.close()
    proc.stderr.close()
    _, status, ru = os.wait4(proc.pid, 0)
    elapsed = time.monotonic() - start
    if status != 0:
        raise SystemExit("failed (%d): %s %s" % (status, " ".join(cmd), err.decode(errors="replace")))
    return ru.ru_maxrss, out.decode().strip(), elapsed


def build(tandem, src, out, tmp):
    script = os.path.join(tmp, os.path.basename(out) + ".tdm")
    with open(script, "w") as f:
        f.write(src)
    subprocess.run([tandem, "build", "-o", out, script], check=True)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tandem", default="bin/tandem")
    ap.add_argument("--size", type=int, default=100 * 1024 * 1024)
    ap.add_argument("--dir", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    tmp = args.dir or tempfile.mkdtemp(prefix="tandem-json-memory-")
    os.makedirs(tmp, exist_ok=True)
    stream_bin = build(args.tandem, STREAM_SRC, os.path.join(tmp, "json-stream"), tmp)
    whole_bin = build(args.tandem, WHOLE_SRC, os.path.join(tmp, "json-whole"), tmp)

    rows = []
    for label, binary in (("JSON.writer", stream_bin), ("JSON.stringify", whole_bin)):
        rss, written, elapsed = run_peak_rusage([binary, str(args.size)])
        rows.append((label, int(written), rss, elapsed))

    print("target bytes: %d" % args.size)
    print("| path | output bytes | peak RSS | time |")
    print("| --- | ---: | ---: | ---: |")
    for label, written, rss, elapsed in rows:
        print("| `%s` | %d | %d KiB | %.2f s |" % (label, written, rss, elapsed))

    if not args.keep and not args.dir:
        for name in os.listdir(tmp):
            os.unlink(os.path.join(tmp, name))
        os.rmdir(tmp)


if __name__ == "__main__":
    main()
