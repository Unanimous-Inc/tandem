"""Collection pipeline: map, filter, map to strings, join, over a million elements.

The Python twin of benchmarks/collection.tdm and .c. List comprehensions are
the idiomatic form of map and filter here; str.join is the idiomatic join.

    python3 benchmarks/collection.py
"""

import os
import sys
import time


def make_ints(n):
    s = 12345
    xs = []
    for _ in range(n):
        s = (s * 16807) % 2147483647
        xs.append(s % 1000003)
    return xs


def hash_text(text):
    h = 0
    for ch in text:
        h = (h * 131 + ord(ch)) % 4294967296
    return h


def main():
    N = int(sys.argv[1]) if len(sys.argv) > 1 else 50000
    assert hash_text("abc") == 1677554
    small = [x for x in (v * 3 + 1 for v in [2, 4, 9, 16, 21]) if x % 7 == 0]
    assert small == [7, 28, 49]

    xs = make_ints(N)

    reps = int(os.environ.get("BENCH_REPEAT", "1"))
    t0 = time.perf_counter()
    for _rep in range(reps):
        mapped = [x * 3 + 1 for x in xs]
        kept = [x for x in mapped if x % 7 == 0]
        parts = [str(x) for x in kept]
        joined = ",".join(parts)
    ms = (time.perf_counter() - t0) * 1000.0

    print(f"collection n={N} kept={len(kept)} sum={sum(kept)} "
          f"length={len(joined)} hash={hash_text(joined)}")
    print(f"elapsed: {ms:.3f} ms")


if __name__ == "__main__":
    main()
