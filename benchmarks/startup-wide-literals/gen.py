#!/usr/bin/env python3
"""Write the three start-up programs this probe measures.

Every entry is 11 code points, so the wide table and the ASCII table differ in
bytes and agree in characters -- the difference between them is the allocation,
not the size of the text a person sees. Nothing reads the table: the only
statement in the program prints a marker, so the number is what start-up pays
for carrying the literals at all.

  gen.py <dir> [entries]
"""
import os
import sys

ENTRIES = int(sys.argv[2]) if len(sys.argv) > 2 else 1000
OUT = sys.argv[1]

WIDE = "héllo wörld"
ASCII = "hello world"


def program(entries, entry_text):
    if not entries:
        return 'println("started");\n'
    rows = "\n".join('  "%s %d",' % (entry_text, i) for i in range(entries))
    return "const TABLE: string[] = [\n%s\n];\nprintln(\"started\");\n" % rows


for name, count, text in (("baseline", 0, ""),
                          ("ascii", ENTRIES, ASCII),
                          ("wide", ENTRIES, WIDE)):
    path = os.path.join(OUT, name + ".tdm")
    with open(path, "w") as f:
        f.write(program(count, text))
    print(path, len(program(count, text)), "bytes")
