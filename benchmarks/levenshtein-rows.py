"""Levenshtein edit distance with two rolling rows.

The Python twin of benchmarks/levenshtein-rows.tdm and .c.

    python3 benchmarks/levenshtein-rows.py [length] [rounds]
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
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 1024
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 1

    a64 = make_string(64, SEED_A)
    b64 = make_string(64, SEED_B)
    assert distance_rows("kitten", "sitting") == 3
    assert distance_rows("book", "back") == 2
    assert distance_rows("", "") == 0
    assert distance_rows("", "abc") == 3
    assert distance_rows(a64, b64) == 36
    assert distance_rows(a64, a64) == 0

    a = make_string(n, SEED_A)
    b = make_string(n, SEED_B)

    reps = int(os.environ.get("BENCH_REPEAT", "1"))
    t0 = time.perf_counter()
    total = 0
    for _rep in range(reps):
        total = 0
        for _ in range(rounds):
            total += distance_rows(a, b)
    ms = (time.perf_counter() - t0) * 1000.0

    print(f"levenshtein-rows n={n} rounds={rounds} distance={total // rounds} "
          f"total={total}")
    print(f"elapsed: {ms:.3f} ms")


if __name__ == "__main__":
    main()
