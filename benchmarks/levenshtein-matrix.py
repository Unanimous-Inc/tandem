"""Levenshtein edit distance with the full (m+1) x (n+1) matrix.

The Python twin of benchmarks/levenshtein-matrix.tdm and .c: same LCG, same
strings, same asserts, same rounds, same output line.

    python3 benchmarks/levenshtein-matrix.py [length] [rounds]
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


def distance(a, b):
    m, n = len(a), len(b)
    d = [[0] * (n + 1) for _ in range(m + 1)]
    for i in range(m + 1):
        d[i][0] = i
    for j in range(n + 1):
        d[0][j] = j
    for i in range(1, m + 1):
        prev, cur, ai = d[i - 1], d[i], a[i - 1]
        for j in range(1, n + 1):
            best = prev[j - 1] + (0 if ai == b[j - 1] else 1)
            if prev[j] + 1 < best:
                best = prev[j] + 1
            if cur[j - 1] + 1 < best:
                best = cur[j - 1] + 1
            cur[j] = best
    return d[m][n]


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 512
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 1

    a64 = make_string(64, SEED_A)
    b64 = make_string(64, SEED_B)
    assert distance("kitten", "sitting") == 3
    assert distance("book", "back") == 2
    assert distance("", "") == 0
    assert distance("", "abc") == 3
    assert distance(a64, b64) == 36
    assert distance(a64, a64) == 0

    a = make_string(n, SEED_A)
    b = make_string(n, SEED_B)

    reps = int(os.environ.get("BENCH_REPEAT", "1"))
    t0 = time.perf_counter()
    total = 0
    for _rep in range(reps):
        total = 0
        for _ in range(rounds):
            total += distance(a, b)
    ms = (time.perf_counter() - t0) * 1000.0

    print(f"levenshtein-matrix n={n} rounds={rounds} distance={total // rounds} "
          f"total={total}")
    print(f"elapsed: {ms:.3f} ms")


if __name__ == "__main__":
    main()
