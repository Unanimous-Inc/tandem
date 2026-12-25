"""Builder shape in Python: collect the pieces, join once."""
import os
import sys
import time

n = int(sys.argv[1]) if len(sys.argv) > 1 else 200000
reps = int(os.environ.get("BENCH_REPEAT", "1"))
t0 = time.monotonic()
for _rep in range(reps):
    parts = []
    for _ in range(n):
        parts.append("abcd")
    joined = "".join(parts)
ms = (time.monotonic() - t0) * 1000.0

h = 0
for ch in joined:
    h = (h * 131 + ord(ch)) % 4294967296
print(f"string-parts n={n} length={len(joined)} hash={h}")
print(f"elapsed: {ms:.3f} ms")
