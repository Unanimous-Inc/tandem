"""A recursive tree walk: build a balanced binary tree, then sum it recursively.

The Python twin of benchmarks/bintree.tdm and .c. Nodes are tuples of
(item, left, right) with None for a leaf's children.

    python3 benchmarks/bintree.py [depth] [rounds]
"""

import os
import sys
import time


def node(item, left, right):
    return (item, left, right)


def bottom_up(depth, item):
    if depth == 0:
        return node(item, None, None)
    return node(item, bottom_up(depth - 1, 2 * item - 1), bottom_up(depth - 1, 2 * item))


def check(t):
    if t is None:
        return 0
    return t[0] + check(t[1]) + check(t[2])


def main():
    depth = int(sys.argv[1]) if len(sys.argv) > 1 else 16
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 8

    assert check(bottom_up(4, 1)) == 186
    assert check(None) == 0

    reps = int(os.environ.get("BENCH_REPEAT", "1"))
    t0 = time.perf_counter()
    total = 0
    for _rep in range(reps):
        total = 0
        for r in range(rounds):
            total += check(bottom_up(depth, r))
    ms = (time.perf_counter() - t0) * 1000.0

    print(f"bintree depth={depth} rounds={rounds} checksum={total}")
    print(f"elapsed: {ms:.3f} ms")


if __name__ == "__main__":
    main()
