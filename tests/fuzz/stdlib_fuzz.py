#!/usr/bin/env python3
"""Deterministic stdlib text-surface fuzzer: feed adversarial byte strings to
the sanitized Tandem driver that exercises HTML escaping, URL decoding, router
matching and cookie/session parsing. Fails on any sanitizer report, signal,
timeout or unexpected exit status.
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SEEDS = [
    b'<script>alert("x&y\'z")</script>',
    b'&lt;tag attr="value" data-x=\'1\'&gt;',
    b'%E2%82%AC%20a+b%zz%00%41%C0%AF%F0%9F%98%80%ED%A0%80',
    b'%',
    b'%%%',
    b'%41%42%43',
    b'/users/:id/posts/:post\n/users/a%20b/7',
    b'/files/*rest\n/files/a/b/c.txt',
    b'/caf\xc3\xa9\n/caf%C3%A9',
    b'/:id\n/',
    b'/*\n/a/b/c',
    b'a=1; b=2',
    b'sid=abc.def; Path=/; HttpOnly; Secure; SameSite=Lax',
    b'  a = 1 ;b= ;  c=3  ',
    b'token=abc=def==',
    b'__Host-sid=AAAA.BBBB; Max-Age=0; Expires=Thu, 01 Jan 1970 00:00:00 GMT',
    b'flag; a=1; =; ; a=2',
    b'',
    b'\x00\x00\x00',
]

TOKENS = [
    b'%', b'%00', b'%ff', b'%c0', b'%80', b'%2f', b'%2F', b'%3a',
    b';', b'=', b':', b'*', b'/', b'?', b'#', b'&', b'<', b'>', b'"', b"'",
    b' ', b'\t', b'\n', b'\r', b'\x00', b'\x80', b'\xff', b'\xc3\xa9',
    b'HttpOnly', b'Secure', b'Path=/', b'Max-Age=1', b'Expires=',
    b'/:id', b'/*rest', b'/users/', b'a=b', b'__Host-', b'..',
]

def mutate(rng: random.Random, data: bytes) -> bytes:
    b = bytearray(data)
    for _ in range(rng.randint(1, 6)):
        if not b:
            b.extend(rng.choice(TOKENS))
            continue
        op = rng.randrange(10)
        if op == 0:
            i = rng.randrange(len(b))
            b[i] = rng.randrange(256)
        elif op == 1:
            i = rng.randrange(len(b) + 1)
            b[i:i] = bytes([rng.randrange(256)])
        elif op == 2:
            i = rng.randrange(len(b))
            n = rng.randint(1, min(24, len(b) - i))
            del b[i:i + n]
        elif op == 3:
            i = rng.randrange(len(b) + 1)
            b[i:i] = rng.choice(TOKENS)
        elif op == 4:
            i = rng.randrange(len(b))
            n = rng.randint(1, min(64, len(b) - i))
            j = rng.randrange(len(b) + 1)
            b[j:j] = b[i:i + n]
        elif op == 5:
            b = b[:rng.randrange(len(b) + 1)]
        elif op == 6:
            i = rng.randrange(len(b))
            j = min(len(b), i + rng.randint(1, 12))
            b[i:j] = rng.choice(TOKENS)
        elif op == 7:
            i = rng.randrange(len(b))
            j = rng.randrange(i, len(b))
            b[i:j] = bytes(rng.randrange(256) for _ in range(rng.randint(0, 8)))
        elif op == 8:
            i = rng.randrange(len(b))
            j = min(len(b), i + rng.randint(1, 30))
            choices = b'abcXYZ0123456789%;=/:*?<>\'"& \n\t\x00\x80\xff'
            b[i:j] = bytes(rng.choice(choices) for _ in range(j - i))
        else:
            other = rng.choice(SEEDS)
            i = rng.randrange(len(b) + 1)
            cut = rng.randrange(len(other) + 1)
            b[i:i] = other[:cut]
        if len(b) > 4096:
            b = b[:4096]
    return bytes(b)

def random_bytes(rng: random.Random) -> bytes:
    n = rng.randrange(0, 512)
    kind = rng.randrange(3)
    if kind == 0:
        return bytes(rng.randrange(256) for _ in range(n))
    if kind == 1:
        alpha = b"abcXYZ0123456789%;=/:*?<>'\"&\\ \n\t\x00\x80\xff"
        return bytes(alpha[rng.randrange(len(alpha))] for _ in range(n))
    return b" ".join(rng.choice(TOKENS) for _ in range(rng.randrange(0, 60)))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--driver", required=True)
    ap.add_argument("--rounds", type=int, default=500)
    ap.add_argument("--seed", type=int, default=0xBADC0DE)
    ap.add_argument("--timeout", type=float, default=5.0)
    ap.add_argument("--fail-dir", default=None)
    args = ap.parse_args()
    env = os.environ.copy()
    env["ASAN_OPTIONS"] = env.get(
        "ASAN_OPTIONS", "detect_leaks=1:abort_on_error=1:allocator_may_return_null=1")
    env["UBSAN_OPTIONS"] = env.get(
        "UBSAN_OPTIONS", "halt_on_error=1:print_stacktrace=1")
    env["LSAN_OPTIONS"] = env.get("LSAN_OPTIONS", "exitcode=23")
    work = Path(tempfile.mkdtemp(prefix="stdlib-fuzz-"))
    fail_dir = Path(args.fail_dir) if args.fail_dir else work / "failures"
    fail_dir.mkdir(parents=True, exist_ok=True)
    path = work / "input.bin"
    rng = random.Random(args.seed)
    bad_markers = [b"AddressSanitizer", b"LeakSanitizer",
                   b"UndefinedBehaviorSanitizer", b"runtime error:"]
    failures = 0
    start = time.time()

    def run_one(label: str, data: bytes) -> None:
        nonlocal failures
        path.write_bytes(data)
        try:
            p = subprocess.run([args.driver, str(path)], cwd=work, env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               timeout=args.timeout)
        except subprocess.TimeoutExpired:
            failures += 1
            out = fail_dir / f"timeout-{label}.bin"
            out.write_bytes(data)
            print(f"FAIL timeout {label} saved={out}", flush=True)
            return
        err = p.stderr
        san = any(marker in err for marker in bad_markers)
        if p.returncode != 0 or san:
            failures += 1
            out = fail_dir / f"crash-{label}.bin"
            out.write_bytes(data)
            print(f"FAIL {label} rc={p.returncode} san={san} saved={out}", flush=True)
            print(err.decode("utf-8", "replace")[-2000:], flush=True)
            print("SOURCE:", repr(data[:400]), flush=True)

    for i, data in enumerate(SEEDS):
        run_one(f"seed-{i}", data)
    for i in range(args.rounds):
        if rng.random() < 0.25:
            data = random_bytes(rng)
        else:
            data = mutate(rng, rng.choice(SEEDS))
        run_one(f"round-{i:05d}", data)
        if (i + 1) % 100 == 0:
            print(f"{i+1}/{args.rounds} ({time.time()-start:.1f}s) failures={failures}", flush=True)
    print(f"done rounds={args.rounds} failures={failures} elapsed={time.time()-start:.1f}s", flush=True)
    return 1 if failures else 0

if __name__ == "__main__":
    sys.exit(main())
