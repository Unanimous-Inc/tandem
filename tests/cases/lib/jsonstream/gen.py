# Generates the JSON stream fixtures with Python's json module: the reference
# output the reader's round trip is checked against.
import json
import os

here = os.path.dirname(os.path.abspath(__file__))

sample = {
    "name": "Ada",
    "escaped": "line\nbreak\ttab\"quote\\slash/",
    "unicode": "héllo 世界 😀",
    "controls": "\u0001\u001f",
    "numbers": [0, -1, 42, 3.5, -0.25, 1e3, -2.5e-2],
    "flags": [True, False, None],
    "nested": {"a": {"b": [1, {"c": "deep"}, []]}, "empty": {}},
    "items": [
        {"id": 1, "name": "first"},
        {"id": 2, "name": "second", "tags": ["x", "y"]},
    ],
}

with open(os.path.join(here, "sample.json"), "w", encoding="utf-8") as f:
    json.dump(sample, f, indent=2, ensure_ascii=True)
    f.write("\n")

with open(os.path.join(here, "expected.json"), "w", encoding="utf-8") as f:
    f.write(json.dumps(sample, separators=(",", ":"), ensure_ascii=False))

lines = [
    {"kind": "object", "n": 1},
    [1, 2, 3],
    "a string with \"quotes\" and \n newline",
    None,
    4.5,
]
with open(os.path.join(here, "lines.ndjson"), "w", encoding="utf-8") as f:
    for i, line in enumerate(lines):
        f.write(json.dumps(line, separators=(",", ":"), ensure_ascii=True))
        if i != len(lines) - 1:
            f.write("\n")
    f.write("\n")
