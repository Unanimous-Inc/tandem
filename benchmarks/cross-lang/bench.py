#!/usr/bin/env python3
"""Cross-language startup-to-exit benchmark: Tandem vs Bun, Node, Deno, Go, C.

Runs each workload as the binary its runtime produces, measuring full process
wall time (fork/exec to exit, output included). Rounds are interleaved with a
rotated order, the load average and child CPU time are recorded per run, and
every variant's result line is compared.

    flock -w 1800 /tmp/capy-heavy.lock env BENCH_ROUNDS=11 python3 bench.py

See README.md for the recorded pass and its method.
"""
import json
import os
import resource
import shutil
import statistics
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(HERE)
BIN = os.path.join(HERE, "build")
ROUNDS = int(os.environ.get("BENCH_ROUNDS", "11"))

WORKLOADS = {
    "hello": {"args": [], "js": "hello.js", "tdm": "cross-lang/hello.tdm", "c": "cross-lang/hello.c"},
    "nbody": {"args": ["1000000"], "js": "nbody.js", "tdm": "nbody.tdm", "c": "nbody.c"},
    "string-parts": {"args": ["2500000"], "js": "string-parts.js", "tdm": "string-parts.tdm", "c": "string-parts.c"},
    "collection": {"args": ["1000000"], "js": "collection.js", "tdm": "collection.tdm", "c": "collection.c"},
}

VARIANTS = [
    ("Tandem LLVM", "tandem-llvm"),
    ("Tandem own", "tandem-own"),
    ("Bun run", "bun-run"),
    ("Bun compile", "bun-compile"),
    ("Node", "node"),
    ("Deno", "deno"),
    ("Go", "go"),
    ("C gcc -O2", "c"),
]


def loadavg():
    try:
        with open("/proc/loadavg") as f:
            return float(f.read().split()[0])
    except OSError:
        return float("nan")


def runtime_size(name):
    p = shutil.which(name)
    return os.path.getsize(os.path.realpath(p)) if p else 0


def command_for(variant, workload):
    w = WORKLOADS[workload]
    js = os.path.join(HERE, w["js"])
    args = w["args"]
    if variant == "tandem-llvm":
        return [os.path.join(BIN, workload + "-tandem-llvm")] + args
    if variant == "tandem-own":
        p = os.path.join(BIN, workload + "-tandem-own")
        return [p] + args if os.path.exists(p) else None
    if variant == "bun-run":
        return ["bun", "run", js] + args
    if variant == "bun-compile":
        return [os.path.join(BIN, workload + "-bun")] + args
    if variant == "node":
        return ["node", js] + args
    if variant == "deno":
        return ["deno", "run", js] + args
    if variant == "go":
        return [os.path.join(BIN, workload + "-go")] + args
    if variant == "c":
        return [os.path.join(BIN, workload + "-c")] + args
    raise ValueError(variant)


def binary_size(variant, workload):
    if variant == "tandem-llvm":
        return os.path.getsize(os.path.join(BIN, workload + "-tandem-llvm"))
    if variant == "tandem-own":
        p = os.path.join(BIN, workload + "-tandem-own")
        return os.path.getsize(p) if os.path.exists(p) else None
    if variant == "bun-run":
        return runtime_size("bun")
    if variant == "bun-compile":
        return os.path.getsize(os.path.join(BIN, workload + "-bun"))
    if variant == "node":
        return runtime_size("node")
    if variant == "deno":
        return runtime_size("deno")
    if variant == "go":
        return os.path.getsize(os.path.join(BIN, workload + "-go"))
    if variant == "c":
        return os.path.getsize(os.path.join(BIN, workload + "-c"))


def run_once(cmd):
    r0 = resource.getrusage(resource.RUSAGE_CHILDREN)
    t0 = time.perf_counter()
    la0 = loadavg()
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=180)
    t1 = time.perf_counter()
    la1 = loadavg()
    r1 = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = (r1.ru_utime - r0.ru_utime) + (r1.ru_stime - r0.ru_stime)
    wall = t1 - t0
    return {
        "wall_ms": wall * 1000.0,
        "cpu_ms": cpu * 1000.0,
        "cpu_share": cpu / wall if wall > 0 else 0.0,
        "load_before": la0,
        "load_after": la1,
        "rc": p.returncode,
        "line": (p.stdout.decode(errors="replace").splitlines() or [""])[0],
        "err": p.stderr.decode(errors="replace")[:200],
    }


def main():
    shapes = {}
    for workload in WORKLOADS:
        shapes[workload] = []
        for label, variant in VARIANTS:
            cmd = command_for(variant, workload)
            if cmd is None:
                print(f"SKIP {workload}/{label}: no binary")
                continue
            try:
                warm = run_once(cmd)
            except FileNotFoundError:
                print(f"SKIP {workload}/{label}: {cmd[0]} not found")
                continue
            if warm["rc"] != 0:
                print(f"SKIP {workload}/{label}: rc={warm['rc']} {warm['err']}")
                continue
            shapes[workload].append((label, variant, cmd, binary_size(variant, workload)))
    order = []
    for workload in WORKLOADS:
        for item in shapes[workload]:
            order.append((workload,) + item)
    rounds_data = {w: {label: [] for label, _, _, _ in shapes[w]} for w in WORKLOADS}
    expected = {}
    for rnd in range(ROUNDS):
        seq = order[rnd % len(order):] + order[:rnd % len(order)]
        for workload, label, variant, cmd, sizes in seq:
            try:
                res = run_once(cmd)
            except subprocess.TimeoutExpired:
                print(f"TIMEOUT {workload}/{label}")
                continue
            if res["rc"] != 0:
                print(f"FAIL {workload}/{label}: rc={res['rc']} {res['err']}")
                continue
            rounds_data[workload][label].append(res)
            if workload not in expected:
                expected[workload] = res["line"]
            elif expected[workload] != res["line"]:
                print(f"OUTPUT MISMATCH {workload}/{label}: {res['line']!r} != {expected[workload]!r}")
    summary = {}
    for workload in WORKLOADS:
        summary[workload] = {}
        for label, variant, cmd, sizes in shapes[workload]:
            rows = rounds_data[workload][label]
            if not rows:
                continue
            walls = sorted(r["wall_ms"] for r in rows)
            summary[workload][label] = {
                "variant": variant,
                "command": " ".join(cmd),
                "binary_bytes": sizes,
                "rounds": len(rows),
                "median_ms": statistics.median(walls),
                "min_ms": walls[0],
                "max_ms": walls[-1],
                "mean_ms": statistics.mean(walls),
                "median_cpu_ms": statistics.median(r["cpu_ms"] for r in rows),
                "median_cpu_share": statistics.median(r["cpu_share"] for r in rows),
                "load_min": min(r["load_before"] for r in rows),
                "load_max": max(max(r["load_before"], r["load_after"]) for r in rows),
                "sample_ms": [round(r["wall_ms"], 3) for r in rows],
                "line": rows[0]["line"],
            }
    out = {"rounds": ROUNDS, "box": "beasted", "results": summary}
    out_path = os.path.join(HERE, "results.json")
    with open(out_path, "w") as f:
        json.dump(out, f, indent=2)
    for workload in WORKLOADS:
        print(f"\n== {workload} {WORKLOADS[workload]['args']}")
        best = min((summary[workload][label]["median_ms"] for label, *_ in shapes[workload]),
                   default=1.0)
        for label, variant, cmd, sizes in shapes[workload]:
            d = summary[workload].get(label)
            if not d:
                continue
            print(
                f"{label:14s} median={d['median_ms']:8.2f} ms "
                f"min={d['min_ms']:8.2f} max={d['max_ms']:8.2f} "
                f"cpu={d['median_cpu_ms']:8.2f} share={d['median_cpu_share']:.2f} "
                f"size={d['binary_bytes']:10d} load={d['load_min']:.2f}-{d['load_max']:.2f} "
                f"vs_fastest={d['median_ms']/best:.2f}x"
            )
    print(f"\nwrote {out_path}")


if __name__ == "__main__":
    main()
