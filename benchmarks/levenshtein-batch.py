"""A batch of Levenshtein distances: many pairs of a fixed length, summed.

The Python twin of benchmarks/levenshtein-batch.tdm and .c.

    python3 benchmarks/levenshtein-batch.py [length] [pairs]
"""

import os
import sys
import time

SEED_A = 12345
SEED_B = 777
ALPHABET = "ACGT"


def make_string(n, seed):
    s = seed
    out = []
    for _ in range(n):
        s = (s * 16807) % 2147483647
        out.append(ALPHABET[(s >> 29) % 4])
    return "".join(out)


def distance_rows(a, b):
    m, n = len(a), len(b)
    prev = list(range(n + 1))
    cur = [0] * (n + 1)
    for i in range(1, m + 1):
        cur[0] = i
        ai = a[i - 1]
        for j in range(1, n + 1):
            best = prev[j - 1] + (0 if ai == b[j - 1] else 1)
            if prev[j] + 1 < best:
                best = prev[j] + 1
            if cur[j - 1] + 1 < best:
                best = cur[j - 1] + 1
            cur[j] = best
        prev, cur = cur, prev
    return prev[n]


def main():
    length = int(sys.argv[1]) if len(sys.argv) > 1 else 128
    pairs = int(sys.argv[2]) if len(sys.argv) > 2 else 32

    assert distance_rows("kitten", "sitting") == 3
    assert distance_rows(make_string(64, SEED_A), make_string(64, SEED_B)) == 36

    strings = [(make_string(length, SEED_A + i * 7919),
                make_string(length, SEED_B + i * 104729)) for i in range(pairs)]

    reps = int(os.environ.get("BENCH_REPEAT", "1"))
    t0 = time.perf_counter()
    total = 0
    for _rep in range(reps):
        total = 0
        for a, b in strings:
            total += distance_rows(a, b)
    ms = (time.perf_counter() - t0) * 1000.0

    print(f"levenshtein-batch len={length} pairs={pairs} total={total}")
    print(f"elapsed: {ms:.3f} ms")


if __name__ == "__main__":
    main()
