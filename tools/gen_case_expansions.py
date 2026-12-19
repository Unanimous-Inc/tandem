#!/usr/bin/env python3
"""Write the C table of case mappings that produce more than one character.

`toUpperCase` in the reference is the full Unicode mapping, and a hundred or so
characters do not map to one character: German ß is SS, the Latin ligatures
spell out, and a few Greek, Armenian and Georgian forms carry their accents into
the uppercase. A one-to-one map cannot express those, so the runtime keeps this
table beside it.

    tools/gen_case_expansions.py            # print the table
    tools/gen_case_expansions.py --write    # rewrite it in runtime/builtins.c

The table is generated from the Python standard library's Unicode database, so
regenerating it after a Python upgrade is how the table follows Unicode.
"""

import argparse
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TARGET = os.path.join(ROOT, "runtime", "builtins.c")

BEGIN = "// ---- generated: case expansions (tools/gen_case_expansions.py) ----"
END = "// ---- end generated ----"


def rows():
    out = []
    for cp in range(0x110000):
        upper = chr(cp).upper()
        if len(upper) > 1:
            out.append((cp, upper))
    return out


def lower_rows():
    # Unicode has exactly one lowercase that is more than one character: a
    # capital I with a dot above is an i and a combining dot, and the mapping is
    # the same in every locale.
    out = []
    for cp in range(0x110000):
        lower = chr(cp).lower()
        if len(lower) > 1:
            out.append((cp, lower))
    return out


def c_string(text):
    parts = []
    for byte in text.encode("utf-8"):
        if byte == 0x22:
            parts.append('\\"')
        elif byte == 0x5C:
            parts.append("\\\\")
        elif 0x20 <= byte < 0x7F:
            parts.append(chr(byte))
        else:
            parts.append("\\x%02x" % byte)
    # A hex escape swallows the character after it, so a string that ends in one
    # is written as two adjacent literals.
    return '"' + "".join(parts) + '"'


def table():
    lines = [
        BEGIN,
        "// Characters whose uppercase is more than one character, in code-point",
        "// order. The one-to-one map cannot express these, and the reference's",
        "// toUpperCase uses the full mapping: a German ß is SS, and the Latin",
        "// ligatures spell out.",
        "typedef struct {",
        "    uint32_t cp;",
        "    const char *upper;",
        "} CaseExpansion;",
        "",
        "static const CaseExpansion CASE_EXPANSIONS[] = {",
    ]
    for cp, upper in rows():
        lines.append("    {0x%04X, %s}," % (cp, c_string(upper)))
    lines.append("    {0, NULL},")
    lines.append("};")
    lines.append("")
    lines.append("// Characters whose lowercase is more than one character. Unicode has")
    lines.append("// exactly one, and it is not contextual: this is the same mapping in")
    lines.append("// every locale.")
    lines.append("static const CaseExpansion CASE_LOWER_EXPANSIONS[] = {")
    for cp, lower in lower_rows():
        lines.append("    {0x%04X, %s}," % (cp, c_string(lower)))
    lines.append("    {0, NULL},")
    lines.append("};")
    lines.append(END)
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write", action="store_true", help="rewrite runtime/builtins.c")
    args = parser.parse_args()
    block = table()
    if not args.write:
        sys.stdout.write(block)
        return 0
    with open(TARGET) as f:
        source = f.read()
    start = source.find(BEGIN)
    if start < 0:
        print("gen_case_expansions: the generated block is not in builtins.c", file=sys.stderr)
        return 1
    end = source.find(END, start)
    if end < 0:
        print("gen_case_expansions: the block has no end marker", file=sys.stderr)
        return 1
    end += len(END)
    with open(TARGET, "w") as f:
        f.write(source[:start] + block + source[end:])
    print("gen_case_expansions: rewrote the table in %s" % TARGET)
    return 0


if __name__ == "__main__":
    sys.exit(main())
