#!/usr/bin/env python3
"""Deterministic corpus-seeded front-end fuzzer.

Checks every source file in tests/cases once through the sanitized compiler's
`check` pass (lexer, parser, checker and constant folder), then mutates the
corpus and runs each mutation. Every input must end in a normal diagnostic or
exit 0; a sanitizer report, signal or timeout fails the run.
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile
import time
from pathlib import Path

TOKENS = [
    b"fn", b"class", b"interface", b"enum", b"import", b"export", b"const",
    b"let", b"return", b"if", b"else", b"for", b"while", b"match", b"async",
    b"await", b"yield", b"new", b"unsafe", b"const", b"i64", b"f64",
    b"{", b"}", b"(", b")", b"[", b"]", b"<", b">", b":", b";", b",", b".",
    b"?", b"!", b"=>", b"...", b"++", b"--", b"===", b"!==", b"&&", b"||",
    b"'", b'"', b"`", b"${", b"/*", b"*/", b"//", b"\\", b"\x00", b"\xff",
    b"\x80", b"\xc3\xa9", b"0x", b"0b", b"1e", b"'\\u", b"${",
]


def mutate(rng: random.Random, data: bytes, corpus: list[bytes]) -> bytes:
    b = bytearray(data)
    for _ in range(rng.randint(1, 8)):
        if not b:
            b.extend(rng.choice(TOKENS))
            continue
        op = rng.randrange(12)
        if op == 0:
            i = rng.randrange(len(b))
            b[i] = rng.randrange(256)
        elif op == 1:
            i = rng.randrange(len(b) + 1)
            b[i:i] = bytes([rng.randrange(256)])
        elif op == 2:
            i = rng.randrange(len(b))
            n = rng.randint(1, min(32, len(b) - i))
            del b[i:i + n]
        elif op == 3:
            i = rng.randrange(len(b) + 1)
            b[i:i] = rng.choice(TOKENS)
        elif op == 4:
            i = rng.randrange(len(b))
            n = rng.randint(1, min(128, len(b) - i))
            j = rng.randrange(len(b) + 1)
            b[j:j] = b[i:i + n]
        elif op == 5:
            b = b[:rng.randrange(len(b) + 1)]
        elif op == 6:
            i = rng.randrange(len(b))
            j = min(len(b), i + rng.randint(1, 16))
            b[i:j] = rng.choice(TOKENS)
        elif op == 7:
            i = rng.randrange(len(b))
            j = rng.randrange(i, len(b))
            b[i:j] = bytes(rng.randrange(256) for _ in range(rng.randint(0, 12)))
        elif op == 8:
            i = rng.randrange(len(b))
            j = min(len(b), i + rng.randint(1, 48))
            choices = b"abcXYZ0123456789{}[]():;,.<>+-*/%\"'`\\ \n\t_=!&|?^~#$@"
            b[i:j] = bytes(rng.choice(choices) for _ in range(j - i))
        elif op == 9:
            other = rng.choice(corpus)
            i = rng.randrange(len(b) + 1)
            cut = rng.randrange(len(other) + 1)
            b[i:i] = other[:cut]
        elif op == 10:
            other = rng.choice(corpus)
            if b:
                i = rng.randrange(len(b))
                b[i:i] = other
        else:
            # A line-level mutation keeps most of a valid program intact.
            lines = bytes(b).splitlines(keepends=True)
            if lines:
                k = rng.randrange(len(lines))
                if rng.random() < 0.5:
                    del lines[k]
                else:
                    lines.insert(k, lines[rng.randrange(len(lines))])
                b = bytearray(b"".join(lines))
        if len(b) > 32768:
            b = b[:32768]
    return bytes(b)


def load_corpus(path: Path, limit: int) -> list[bytes]:
    files = sorted(path.glob("*.tdm"))
    out: list[bytes] = []
    for file in files:
        try:
            data = file.read_bytes()
        except OSError:
            continue
        if 0 < len(data) <= limit:
            out.append(data)
    return out


def setup_root(root: Path, corpus_dir: Path, work: Path) -> Path:
    std = root / "std"
    lib = root / "lib"
    if std.exists():
        os.symlink(std, work / "std")
    if lib.exists():
        os.symlink(lib, work / "lib")
    cases = work / "tests" / "cases"
    cases.mkdir(parents=True)
    if (corpus_dir / "lib").exists():
        os.symlink(corpus_dir / "lib", cases / "lib")
    return cases / "fuzz-input.tdm"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--compiler", required=True)
    ap.add_argument("--corpus", required=True)
    ap.add_argument("--rounds", type=int, default=500)
    ap.add_argument("--seed", type=int, default=0xC0FFEE)
    ap.add_argument("--timeout", type=float, default=5.0)
    ap.add_argument("--fail-dir", default=None)
    args = ap.parse_args()

    corpus_dir = Path(args.corpus)
    corpus = load_corpus(corpus_dir, 32768)
    if not corpus:
        print(f"FAIL corpus-fuzz: no .tdm files in {corpus_dir}", flush=True)
        return 1

    env = os.environ.copy()
    env["ASAN_OPTIONS"] = env.get(
        "ASAN_OPTIONS", "detect_leaks=1:abort_on_error=1:allocator_may_return_null=1")
    env["UBSAN_OPTIONS"] = env.get(
        "UBSAN_OPTIONS", "halt_on_error=1:print_stacktrace=1")
    env["LSAN_OPTIONS"] = env.get("LSAN_OPTIONS", "exitcode=23")

    work = Path(tempfile.mkdtemp(prefix="corpus-fuzz-"))
    # Let cases keep their relative "../../std" and "../../lib" imports.
    root = Path(__file__).resolve().parents[2]
    input_path = setup_root(root, corpus_dir, work)
    fail_dir = Path(args.fail_dir) if args.fail_dir else work / "failures"
    fail_dir.mkdir(parents=True, exist_ok=True)
    rng = random.Random(args.seed)
    bad_markers = [b"AddressSanitizer", b"LeakSanitizer",
                   b"UndefinedBehaviorSanitizer", b"runtime error:"]
    failures = 0
    start = time.time()

    def run_one(label: str, src: bytes) -> None:
        nonlocal failures
        input_path.write_bytes(src)
        try:
            p = subprocess.run([args.compiler, "check", str(input_path)], cwd=work,
                               env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               timeout=args.timeout)
        except subprocess.TimeoutExpired:
            failures += 1
            out = fail_dir / f"timeout-{label}.tdm"
            out.write_bytes(src)
            print(f"FAIL timeout {label} saved={out}", flush=True)
            return
        err = p.stderr
        san = any(marker in err for marker in bad_markers)
        if p.returncode not in (0, 1) or san:
            failures += 1
            out = fail_dir / f"crash-{label}.tdm"
            out.write_bytes(src)
            print(f"FAIL {label} rc={p.returncode} san={san} saved={out}", flush=True)
            print(err.decode("utf-8", "replace")[-2000:], flush=True)
            print("SOURCE:", repr(src[:400]), flush=True)

    for i, case in enumerate(corpus):
        run_one(f"corpus-{i}", case)
    for i in range(args.rounds):
        data = mutate(rng, rng.choice(corpus), corpus)
        run_one(f"round-{i:05d}", data)
        if (i + 1) % 100 == 0:
            print(f"{i+1}/{args.rounds} ({time.time()-start:.1f}s) failures={failures}", flush=True)
    print(f"done corpus-rounds={args.rounds} corpus={len(corpus)} failures={failures} elapsed={time.time()-start:.1f}s", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
