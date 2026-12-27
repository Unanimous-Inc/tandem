#!/usr/bin/env python3
"""Write the crush benchmark corpus (fixed seed, reproducible).

mixed.bin  2 MiB of words from a 50-word list, 1 MiB of LCG binary integers,
           1 MiB of sparse zero runs with short random tails.
repo.tar   `git archive --format=tar HEAD` of this repository.
"""
import os
import random
import struct
import subprocess
import sys

WORDS = [
    "the", "quick", "brown", "fox", "jumps", "over", "lazy", "dog", "and",
    "then", "when", "where", "which", "there", "their", "would", "could",
    "should", "about", "after", "before", "between", "because", "though",
    "through", "people", "little", "matter", "number", "system", "world",
    "water", "great", "small", "large", "light", "night", "right", "place",
    "house", "point", "sound", "power", "plant", "close", "black", "white",
    "green", "crush", "tandem",
]


def text(n, rng):
    out, total = [], 0
    while total < n:
        w = rng.choice(WORDS)
        out.append(w)
        total += len(w) + 1
    return " ".join(out)[:n].encode()


def binary(n):
    b = bytearray()
    x = 0x12345678
    while len(b) < n:
        x = (x * 1664525 + 1013904223) & 0xFFFFFFFF
        b += struct.pack("<I", x)
    return bytes(b[:n])


def sparse(n, rng):
    out = bytearray()
    while len(out) < n:
        out += b"\x00" * rng.randint(1, 200)
        out += bytes([rng.randint(1, 255) for _ in range(rng.randint(1, 12))])
    return bytes(out[:n])


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "bench/crush/corpus"
    os.makedirs(out, exist_ok=True)
    rng = random.Random(1234)
    data = text(2 * 1024 * 1024, rng) + binary(1024 * 1024) + sparse(1024 * 1024, rng)
    with open(os.path.join(out, "mixed.bin"), "wb") as f:
        f.write(data)
    subprocess.run(
        ["git", "archive", "--format=tar", "-o", os.path.join(out, "repo.tar"), "HEAD"],
        check=True,
    )
    print(f"mixed.bin {len(data)} B, repo.tar written under {out}")


if __name__ == "__main__":
    main()
