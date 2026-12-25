"""Maps and sets at scale, in Python: dict and set, which are the point of the
comparison."""
import os
import sys
import time

n = int(sys.argv[1]) if len(sys.argv) > 1 else 1000000
reps = int(os.environ.get("BENCH_REPEAT", "1"))
t0 = time.monotonic()
for _rep in range(reps):
    m = {}
    s = 12345
    for i in range(n):
        s = (s * 16807) % 2147483647
        m["k" + str(s % 1000003)] = i
    st = set()
    s = 777
    for _ in range(n):
        s = (s * 16807) % 2147483647
        st.add(s % 1000003)
    found = 0
    s = 4242
    for _ in range(n):
        s = (s * 16807) % 2147483647
        if "k" + str(s % 1000003) in m:
            found += 1
    hits = 0
    s = 999
    for _ in range(n):
        s = (s * 16807) % 2147483647
        if (s % 1000003) in st:
            hits += 1
ms = (time.monotonic() - t0) * 1000.0
print(f"map-set n={n} size={len(m)} set={len(st)} found={found} hits={hits}")
print(f"elapsed: {ms:.3f} ms")
