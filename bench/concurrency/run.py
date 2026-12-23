#!/usr/bin/env python3
"""Driver for bench/concurrency: tandem's runtime against tokio, on one box.

Every row is run for both implementations inside the same round, so the two
sides of a ratio are measured seconds apart under the same contention (the
discipline benchmarks/README-bench.md sets out). Each run appends one JSON line
to results/raw.jsonl with its load average and the share of a CPU it held, and
`report` turns that file into the tables.

    ./run.sh micro            spawn, channels, timers, cancellation, blocking
    ./run.sh io               echo and http servers at 100/1000/10000 conns
    ./run.sh perf             the same rows again under perf stat
    ./run.sh all
    ./run.sh report           rebuild results.md from raw.jsonl

Nothing here takes the heavy lock by itself: run.sh wraps the whole thing in
flock, so a round is never interleaved with another lane's compile.
"""

import json
import os
import re
import socket
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
TANDEM = ROOT / "bin" / "tandem"
RTBENCH = HERE / "tokio-runner" / "target" / "release" / "rtbench"
TMP = Path(os.environ.get("BENCH_TMP", "/tmp/conc-bench"))
RESULTS = HERE / "results"
RAW = RESULTS / "raw.jsonl"

REPS = int(os.environ.get("REPS", "10"))
IO_REPS = int(os.environ.get("IO_REPS", "5"))
PERF_REPS = int(os.environ.get("PERF_REPS", "3"))
TIMEOUT = int(os.environ.get("BENCH_TIMEOUT", "600"))


def loadavg():
    return open("/proc/loadavg").read().split()[0]


def cpu_model():
    try:
        for line in open("/proc/cpuinfo"):
            if line.startswith("model name"):
                return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return "unknown"


def nproc():
    return os.cpu_count() or 1


def rss_kb(pid):
    """(VmHWM, VmRSS) for a live process, in kB."""
    hwm = rss = 0
    try:
        with open(f"/proc/{pid}/status") as f:
            for line in f:
                if line.startswith("VmHWM:"):
                    hwm = int(line.split()[1])
                elif line.startswith("VmRSS:"):
                    rss = int(line.split()[1])
    except OSError:
        pass
    return hwm, rss


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def wait_port(port, deadline=15.0):
    end = time.time() + deadline
    while time.time() < end:
        try:
            with socket.create_connection(("127.0.0.1", port), 0.2):
                return True
        except OSError:
            time.sleep(0.02)
    return False


def last_json(out):
    for line in reversed(out.strip().splitlines()):
        line = line.strip()
        if line.startswith("{"):
            try:
                return json.loads(line)
            except json.JSONDecodeError:
                continue
    return None


def run(cmd, env=None, timeout=None):
    """Run one bench command; return dict with its JSON, wall, and CPU share."""
    e = dict(os.environ)
    if env:
        e.update({k: str(v) for k, v in env.items()})
    t0 = time.time()
    before = os.times()
    try:
        p = subprocess.run(
            cmd, capture_output=True, text=True, env=e, timeout=timeout or TIMEOUT
        )
    except subprocess.TimeoutExpired:
        return {"error": "timeout", "wall_s": time.time() - t0}
    wall = time.time() - t0
    after = os.times()
    cpu = (after.children_user - before.children_user) + (
        after.children_system - before.children_system
    )
    rec = {
        "wall_s": round(wall, 4),
        "cpu_share": round(min(99.0, cpu / wall) if wall > 0 else 0.0, 3),
        "rc": p.returncode,
    }
    j = last_json(p.stdout)
    if j:
        rec.update(j)
    else:
        rec["error"] = (p.stderr or p.stdout).strip().splitlines()[-1:] or "no json"
    return rec


SEEN = None


def seen_keys():
    global SEEN
    if SEEN is None:
        SEEN = set()
        if RAW.exists():
            for line in RAW.read_text().splitlines():
                if not line.strip():
                    continue
                try:
                    e = json.loads(line)
                except json.JSONDecodeError:
                    continue
                SEEN.add((e["row"], e["impl"], json.dumps(e["params"], sort_keys=True), e["rep"]))
    return SEEN


def record(row, impl, params, rep, rec, extra=None):
    key = (row, impl, json.dumps(params, sort_keys=True), rep)
    if key in seen_keys():
        return
    seen_keys().add(key)
    entry = {
        "row": row,
        "impl": impl,
        "params": params,
        "rep": rep,
        "load": loadavg(),
        "at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "out": rec,
    }
    if extra:
        entry.update(extra)
    RESULTS.mkdir(parents=True, exist_ok=True)
    with open(RAW, "a") as f:
        f.write(json.dumps(entry) + "\n")
    tail = rec.get("error") or (
        rec.get("ns_per_task")
        or rec.get("ns_per_msg")
        or rec.get("ns_per_register_cancel")
        or rec.get("late_median_us")
        or rec.get("wall_ms")
        or rec.get("rps")
    )
    print(
        f"  {row:<16} {impl:<7} r{rep} {params} -> {tail}  (cpu {rec.get('cpu_share')}, load {entry['load']})",
        flush=True,
    )


def tandem_bin(name):
    path = TMP / name
    if path.exists():
        return path
    TMP.mkdir(parents=True, exist_ok=True)
    src = HERE / "tandem" / f"{name}.tdm"
    p = subprocess.run(
        [str(TANDEM), "build", str(src), "-o", str(path)], capture_output=True, text=True
    )
    if p.returncode != 0:
        sys.exit(f"tandem build {name} failed:\n{p.stderr[-2000:]}")
    return path


# ---------------------------------------------------------------- micro rows


def row_spawn(reps):
    """Two rows, because tandem has two things a caller may call a task.

    spawn-nop      tandem: an async call that never suspends (the promise is
                   already settled, no scheduler entry is made)
                   tokio:  tokio::spawn of an immediate return (queued, polled once)
    spawn-suspend  tandem: an async call that suspends once on delay(0)
                   tokio:  tokio::spawn of a sleep(0) -- the same park on a timer
    The tokio yield_now row is the floor between them and is reported beside.
    """
    for n in (10_000, 1_000_000):
        for rep in range(1, reps + 1):
            first_tandem = rep % 2 == 1
            order = (
                [("tandem", [str(tandem_bin("spawn")), "nop", str(n)], {}),
                 ("tokio", [str(RTBENCH), "spawn", str(n)], {"WORKERS": 4})]
                if first_tandem
                else [("tokio", [str(RTBENCH), "spawn", str(n)], {"WORKERS": 4}),
                      ("tandem", [str(tandem_bin("spawn")), "nop", str(n)], {})]
            )
            for impl, cmd, env in order:
                record("spawn-nop", impl, {"n": n}, rep, run(cmd, env))

    for n in (10_000, 1_000_000):
        for rep in range(1, reps + 1):
            rec = run([str(tandem_bin("spawn")), "nap", str(n)])
            record("spawn-suspend", "tandem", {"n": n}, rep, rec)
            rec = run([str(RTBENCH), "spawn", str(n)], {"WORKERS": 4, "SUSPEND": "sleep"})
            record("spawn-suspend", "tokio", {"n": n, "suspend": "sleep"}, rep, rec)
            rec = run([str(RTBENCH), "spawn", str(n)], {"WORKERS": 4, "SUSPEND": "yield"})
            record("spawn-suspend", "tokio", {"n": n, "suspend": "yield"}, rep, rec)


def row_channel(reps):
    for bounded in (True, False):
        for size in (8, 1024):
            n = 1_000_000
            sub = "channel-bounded" if bounded else "channel-unbounded"
            for rep in range(1, reps + 1):
                rec = run(
                    [str(RTBENCH), sub, str(n), str(size), "4"], {"WORKERS": 4}
                )
                record(sub, "tokio", {"n": n, "msg_bytes": size, "producers": 4}, rep, rec)
                record(sub, "tandem", {"n": n, "msg_bytes": size}, rep,
                       {"error": "no channel primitive"})


def row_timer(reps):
    for rep in range(1, reps + 1):
        if rep % 2 == 1:
            record("timer", "tandem", {"n": 10000, "ms": 1000}, rep,
                   run([str(tandem_bin("timer")), "10000", "1000"]))
            record("timer", "tokio", {"n": 10000, "ms": 1000}, rep,
                   run([str(RTBENCH), "timer", "10000", "1000"], {"WORKERS": 4}))
        else:
            record("timer", "tokio", {"n": 10000, "ms": 1000}, rep,
                   run([str(RTBENCH), "timer", "10000", "1000"], {"WORKERS": 4}))
            record("timer", "tandem", {"n": 10000, "ms": 1000}, rep,
                   run([str(tandem_bin("timer")), "10000", "1000"]))

    for rep in range(1, reps + 1):
        record("timer-cost", "tandem", {"n": 200000}, rep,
               run([str(tandem_bin("timer-cost")), "200000"]))
        record("timer-cost", "tokio", {"n": 200000}, rep,
               run([str(RTBENCH), "timer-cost", "200000"]))
        record("timer", "tandem", {"n": 100000, "ms": 100}, rep,
               run([str(tandem_bin("timer")), "100000", "100"]))
        record("timer", "tokio", {"n": 100000, "ms": 100}, rep,
               run([str(RTBENCH), "timer", "100000", "100"], {"WORKERS": 4}))


def row_block(reps):
    path = TMP / "block-file"
    if not path.exists():
        TMP.mkdir(parents=True, exist_ok=True)
        with open(path, "wb") as f:
            f.write(os.urandom(1024) * (16 * 1024))  # 16 MiB
    for rep in range(1, reps + 1):
        if rep % 2 == 1:
            record("block", "tandem", {"n": 32}, rep,
                   run([str(tandem_bin("block")), "32", str(path)]))
            record("block", "tokio", {"n": 32}, rep,
                   run([str(RTBENCH), "block", "32", str(path)], {"WORKERS": 4}))
        else:
            record("block", "tokio", {"n": 32}, rep,
                   run([str(RTBENCH), "block", "32", str(path)], {"WORKERS": 4}))
            record("block", "tandem", {"n": 32}, rep,
                   run([str(tandem_bin("block")), "32", str(path)]))


def row_cancel(reps):
    for rep in range(1, reps + 1):
        record("cancel", "tokio", {"n": 1000, "held": 1 << 20}, rep,
               run([str(RTBENCH), "cancel", "1000", str(1 << 20)], {"WORKERS": 4}))
        record("cancel", "tandem", {"n": 1000, "held": 1 << 20}, rep,
               run([str(tandem_bin("cancel")), "1000", str(1 << 20)]))


# ------------------------------------------------------------------- io rows


def io_one(kind, impl, server_cmd, port_arg_idx, payload, conns, reqs, reps):
    """Start a server, drive it with the shared load generator, sample its RSS."""
    port = free_port()
    cmd = []
    for i, part in enumerate(server_cmd):
        cmd.append(str(port) if i == port_arg_idx else part)
    log = open(TMP / f"server-{kind}-{impl}.log", "w")
    srv = subprocess.Popen(
        cmd, stdout=log, stderr=subprocess.STDOUT, start_new_session=True
    )
    try:
        if not wait_port(port):
            record(kind, impl, {"conns": conns, "size": payload}, 0,
                   {"error": "server did not listen"})
            return
        for rep in range(1, reps + 1):
            rec = run(
                [str(RTBENCH), "loadgen", kind, str(port), str(conns),
                 str(reqs), str(payload)],
                {"WORKERS": 2},
            )
            hwm, rss = rss_kb(srv.pid)
            record(kind, impl,
                   {"conns": conns, "size": payload, "reqs": reqs}, rep, rec,
                   {"server_rss_kb": rss, "server_peak_rss_kb": hwm})
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=5)
        except subprocess.TimeoutExpired:
            srv.kill()
        log.close()


def rows_io(reps):
    echo_t = [str(tandem_bin("echo-server")), 0]
    echo_k = [str(RTBENCH), "echo-server", 0]
    http_t = [str(tandem_bin("http-server")), 0]
    http_k = [str(RTBENCH), "http-server", 0]
    for payload in (1024, 65536):
        for conns in (100, 1000, 10000):
            # keep total traffic bounded: about 128 MiB per configuration
            reqs = max(1, min(50, int((128 << 20) / (conns * payload))))
            for impl, cmd, idx in (("tandem", echo_t, 1), ("tokio", echo_k, 2)):
                io_one("echo", impl, cmd, idx, payload, conns, reqs, reps)
            for impl, cmd, idx in (("tandem", http_t, 1), ("tokio", http_k, 2)):
                io_one("http", impl, cmd, idx, payload, conns, reqs, reps)


# ---------------------------------------------------------------- perf pass


def perf_run(cmd, env=None):
    """Run one bench under perf stat; return its JSON plus retired instructions."""
    e = dict(os.environ)
    if env:
        e.update({k: str(v) for k, v in env.items()})
    full = [
        "sudo", "-n", "perf", "stat", "-x,", "-e",
        "instructions,cycles,task-clock", "--",
    ] + cmd
    try:
        p = subprocess.run(full, capture_output=True, text=True, env=e, timeout=TIMEOUT)
    except subprocess.TimeoutExpired:
        return {"error": "timeout"}
    rec = {}
    for line in p.stderr.splitlines():
        parts = line.split(",")
        if len(parts) < 3:
            continue
        try:
            value = float(parts[0])
        except ValueError:
            continue
        if parts[2].startswith("instructions"):
            rec["instructions"] = value
        elif parts[2].startswith("cycles"):
            rec["cycles"] = value
        elif parts[2].startswith("task-clock"):
            rec["task_clock_ms"] = value
    j = last_json(p.stdout)
    if j:
        rec.update(j)
    else:
        rec["error"] = "no json"
    return rec


def rows_perf(reps):
    """Instructions retired per operation, where perf permits.

    Only the rows whose work is one repeated operation: a task, a message, a
    timer pair. The I/O rows are wall-clock questions and perf's own overhead
    distorts a loopback server, so they are left to the wall-clock table.
    """
    for rep in range(1, reps + 1):
        rec = perf_run([str(tandem_bin("spawn")), "nop", "10000"])
        if "instructions" in rec:
            rec["instr_per_op"] = rec["instructions"] / 10000
        record("perf-spawn-nop", "tandem", {"n": 10000}, rep, rec)

        rec = perf_run([str(RTBENCH), "spawn", "10000"], {"WORKERS": 4})
        if "instructions" in rec:
            rec["instr_per_op"] = rec["instructions"] / 10000
        record("perf-spawn-nop", "tokio", {"n": 10000}, rep, rec)

        rec = perf_run([str(tandem_bin("spawn")), "nap", "10000"])
        if "instructions" in rec:
            rec["instr_per_op"] = rec["instructions"] / 10000
        record("perf-spawn-suspend", "tandem", {"n": 10000}, rep, rec)

        rec = perf_run([str(RTBENCH), "spawn", "10000"], {"WORKERS": 4, "SUSPEND": "sleep"})
        if "instructions" in rec:
            rec["instr_per_op"] = rec["instructions"] / 10000
        record("perf-spawn-suspend", "tokio", {"n": 10000}, rep, rec)

        rec = perf_run([str(tandem_bin("timer-cost")), "20000"])
        if "instructions" in rec:
            rec["instr_per_op"] = rec["instructions"] / 20000
        record("perf-timer-cost", "tandem", {"n": 20000}, rep, rec)

        rec = perf_run([str(RTBENCH), "timer-cost", "20000"])
        if "instructions" in rec:
            rec["instr_per_op"] = rec["instructions"] / 20000
        record("perf-timer-cost", "tokio", {"n": 20000}, rep, rec)


# --------------------------------------------------------------------- report


def median(xs):
    xs = sorted(xs)
    if not xs:
        return None
    n = len(xs)
    return xs[n // 2] if n % 2 else (xs[n // 2 - 1] + xs[n // 2]) / 2


def load_raw():
    entries = []
    if RAW.exists():
        for line in RAW.read_text().splitlines():
            if line.strip():
                entries.append(json.loads(line))
    return entries


def group(entries):
    """{(row, impl, params-json): [out, ...]} with non-ok runs dropped."""
    g = {}
    for e in entries:
        out = e["out"]
        if out.get("error"):
            g.setdefault((e["row"], e["impl"], json.dumps(e["params"], sort_keys=True),
                          "error"), []).append(out)
            continue
        key = (e["row"], e["impl"], json.dumps(e["params"], sort_keys=True), "ok")
        g.setdefault(key, []).append(out)
    return g


def report():
    entries = load_raw()
    g = group(entries)
    rows = sorted({k[0] for k in g})
    out = []
    out.append("# tandem's runtime against tokio: measured\n")
    out.append(
        f"Machine: {cpu_model()}, {nproc()} CPUs. "
        f"Kernel: {os.uname().release}. Driver: bench/concurrency/run.sh.\n"
    )
    out.append(
        "Every row is the median over its repetitions of the same two programs, "
        "run inside one round so both sides met the same contention. Each raw "
        "line in results/raw.jsonl carries the load average and the CPU share of "
        "the run that produced it.\n"
    )

    def table(metric, unit, title, fmt="{:.2f}"):
        out.append(f"## {title}\n")
        out.append(f"| row | params | tandem | tokio | tokio/tandem | rows |")
        out.append("|---|---|---|---|---|---|")
        for row in rows:
            params = sorted({
                json.loads(k[2])
                for k in g
                if k[0] == row
            }, key=lambda d: json.dumps(d, sort_keys=True))
            for p in params:
                pj = json.dumps(p, sort_keys=True)
                a = median([o.get(metric) for o in g.get((row, "tandem", pj, "ok"), [])
                            if o.get(metric) is not None])
                b = median([o.get(metric) for o in g.get((row, "tokio", pj, "ok"), [])
                            if o.get(metric) is not None])
                na = len(g.get((row, "tandem", pj, "ok"), []))
                nb = len(g.get((row, "tokio", pj, "ok"), []))
                if a is None and b is None:
                    continue
                ratio = ""
                if a and b:
                    ratio = fmt.format(b / a)
                out.append(
                    f"| {row} | {pj} | "
                    f"{'' if a is None else fmt.format(a)} | "
                    f"{'' if b is None else fmt.format(b)} | {ratio} | {na}/{nb} |"
                )
        out.append("")

    table("ns_per_task", "ns", "Spawn and join, ns per task")
    table("ns_per_msg", "ns", "Channel throughput, ns per message")
    table("ns_per_register_cancel", "ns", "Timer register + cancel, ns per pair")
    table("late_median_us", "us", "Timer lateness, microseconds")
    table("wall_ms", "ms", "Wall time, ms (timers, blocking reads, servers)")

    errors = sorted({(k[0], k[1], k[2], o.get("error"))
                     for k, v in g.items() if k[3] == "error" for o in v})
    if errors:
        out.append("## Runs that produced no number\n")
        out.append("| row | impl | params | what happened |")
        out.append("|---|---|---|---|")
        for row, impl, pj, err in errors:
            out.append(f"| {row} | {impl} | {pj} | {err} |")
        out.append("")

    text = "\n".join(out) + "\n"
    (RESULTS / "tables.md").write_text(text)
    print(text)


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "micro"
    RESULTS.mkdir(parents=True, exist_ok=True)
    TMP.mkdir(parents=True, exist_ok=True)
    if not RTBENCH.exists():
        sys.exit(f"build the tokio side first: {RTBENCH} is missing")
    if mode == "micro":
        row_spawn(REPS)
        row_channel(REPS)
        row_timer(REPS)
        row_block(REPS)
        row_cancel(REPS)
    elif mode == "io":
        rows_io(IO_REPS)
    elif mode == "perf":
        rows_perf(PERF_REPS)
    elif mode == "report":
        report()
    else:
        sys.exit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
