#!/usr/bin/env python3
"""Deterministic front-end fuzzer: run the sanitized compiler on arbitrary
bytes and mutations of valid Tandem programs, failing on any sanitizer report,
signal, or timeout. Every input must produce a normal diagnostic or exit 0.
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
    b'''fn add(a: f64, b: f64): f64 { return a + b; }
const mul = (a: f64, b: f64): f64 => a * b;
assert(add(2, 3) === 5 && mul(3, 4) === 12);
''',
    b'''class Animal {
  name: string;
  constructor(self: Animal, name: string) { self.name = name; }
  speak(self: Animal): string { return self.name; }
}
class Dog extends Animal {
  speak(self: Dog): string { return "woof: " + self.name; }
}
const d = new Dog("fido");
assert(d.speak().includes("woof"));
''',
    b'''interface Named { name: string; greet(): string; }
class Person implements Named {
  name: string;
  constructor(self: Person, name: string) { self.name = name; }
  greet(self: Person): string { return "hi, " + self.name; }
}
const p = new Person("Ada");
assert(p.greet() === "hi, Ada");
''',
    b'''fn* counter(limit: f64) {
  let i = 0;
  while (i < limit) { yield i; i++; }
}
const seen = [];
for (const v of counter(3)) { seen.push(v); }
assert(seen.join("") === "012");
''',
    b'''{ const x = [1, 2, 3]; let total = 0; for (const v of x) total += v; assert(total === 6); }
''',
    b'''enum Color { Red, Green = 5, Blue }
const c: Color = Color.Blue;
let seen = "";
switch (c) { case Color.Red: seen = "red"; break; case Color.Blue: seen = "blue"; break; default: seen = "other"; }
assert(seen === "blue");
''',
    b'''fn id<T>(x: T): T { return x; }
class Box<T> { value: T; constructor(self: Box<T>, v: T) { self.value = v; } get(self: Box<T>): T { return self.value; } }
const b = new Box(42);
assert(b.get() === 42 && id("x") === "x");
''',
    b'''const name = "tandem";
const s = `hello ${name} / ${1 + 2}`;
const re = /a+b?/gi;
assert(re.test("aaab"));
const obj = { a: 1, "b": [2, 3], c: () => 4 };
assert(obj.c() === 4);
''',
]

REGRESSIONS = [
    # The Date native setter specs used to read past the one-entry MS name array.
    b'const d = new Date(0);\nconst a = d.setUTCHours(1, 2, 3, 4);\nconst b = d.setFullYear(2020, 1, 2);\nconst c = d.setUTCMinutes(2, 3, 4);\nconst e = d.setSeconds(1, 2);\n',
    # A class with a method used to leak the ownership checker's seen map.
    b'class C { x: f64 = 0; m(self: C): f64 { return self.x; } }\nconst c = new C();\nc.m();\n',
    # A failed qualified-name parse used to leak its Buf.
    b'fn f(x: a.1): void { x; }\n',
    # A bad escape or a bad template expression used to leak the literal Buf.
    b'const s = "\\x";\n',
    b'const t = `x ${"\\u12"} y`;\n',
]

TOKENS = [b"fn", b"class", b"interface", b"enum", b"import", b"export", b"const", b"let", b"return",
          b"if", b"else", b"for", b"while", b"match", b"async", b"await", b"yield", b"new", b"unsafe",
          b"{", b"}", b"(", b")", b"[", b"]", b"<", b">", b":", b";", b",", b".", b"?", b"!",
          b"=>", b"...", b"++", b"--", b"===", b"!==", b"&&", b"||", b"'", b'"', b"`", b"${",
          b"/*", b"*/", b"//", b"\\", b"\x00", b"\xff", b"\x80", b"\xc3\xa9"]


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
            choices = b"abcXYZ0123456789{}[]():;,.<>+-*/%\"'`\\ \n\t"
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
        alpha = b"abcXYZ0123456789{}[]():;,.<>+-*/%\"'`\\ \n\t_=!&|?^~#$@"
        return bytes(alpha[rng.randrange(len(alpha))] for _ in range(n))
    return b" ".join(rng.choice(TOKENS) for _ in range(rng.randrange(0, 60)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--compiler", required=True)
    ap.add_argument("--rounds", type=int, default=500)
    ap.add_argument("--seed", type=int, default=0xC0FFEE)
    ap.add_argument("--timeout", type=float, default=5.0)
    ap.add_argument("--fail-dir", default=None)
    args = ap.parse_args()
    env = os.environ.copy()
    env["ASAN_OPTIONS"] = env.get(
        "ASAN_OPTIONS", "detect_leaks=1:abort_on_error=1:allocator_may_return_null=1")
    env["UBSAN_OPTIONS"] = env.get(
        "UBSAN_OPTIONS", "halt_on_error=1:print_stacktrace=1")
    env["LSAN_OPTIONS"] = env.get("LSAN_OPTIONS", "exitcode=23")
    work = Path(tempfile.mkdtemp(prefix="front-fuzz-"))
    fail_dir = Path(args.fail_dir) if args.fail_dir else work / "failures"
    fail_dir.mkdir(parents=True, exist_ok=True)
    path = work / "input.tdm"
    rng = random.Random(args.seed)
    bad_markers = [b"AddressSanitizer", b"LeakSanitizer",
                   b"UndefinedBehaviorSanitizer", b"runtime error:"]
    failures = 0
    start = time.time()

    def run_one(label: str, src: bytes) -> None:
        nonlocal failures
        path.write_bytes(src)
        try:
            p = subprocess.run([args.compiler, "check", str(path)], cwd=work, env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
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

    for i, src in enumerate(SEEDS):
        run_one(f"seed-{i}", src)
    for i, src in enumerate(REGRESSIONS):
        run_one(f"regression-{i}", src)
    for i in range(args.rounds):
        if rng.random() < 0.25:
            src = random_bytes(rng)
        else:
            src = mutate(rng, rng.choice(SEEDS))
        run_one(f"round-{i:05d}", src)
        if (i + 1) % 100 == 0:
            print(f"{i+1}/{args.rounds} ({time.time()-start:.1f}s) failures={failures}", flush=True)
    print(f"done rounds={args.rounds} failures={failures} elapsed={time.time()-start:.1f}s", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
