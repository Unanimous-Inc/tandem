#!/usr/bin/env python3
"""Generate runtime/hpack_tables.h from RFC 7541 (HPACK).

The static header table (Appendix A) and the Huffman code (Appendix B) are
copied from the RFC text rather than from memory, so they are exact.

    curl -s https://www.rfc-editor.org/rfc/rfc7541.txt -o /tmp/rfc7541.txt
    tools/gen_hpack.py /tmp/rfc7541.txt
"""

import re
import sys

ROOT = __file__.rsplit("/tools/", 1)[0]


def static_table(lines):
    table = {}
    inside = False
    for line in lines:
        if line.startswith("Appendix A."):
            inside = True
            continue
        if line.startswith("Appendix B."):
            break
        if not inside:
            continue
        m = re.match(r"\s*\|\s*(\d+)\s*\|\s*(\S+)\s*\|\s*(.*?)\s*\|\s*$", line)
        if m:
            table[int(m.group(1))] = (m.group(2), m.group(3))
    if len(table) != 61:
        sys.exit("expected 61 static table entries, found %d" % len(table))
    return table


def huffman_table(lines):
    codes = {}
    inside = False
    for line in lines:
        if line.startswith("Appendix B."):
            inside = True
            continue
        if not inside:
            continue
        m = re.search(r"\(\s*(\d+)\)\s+\|[01|]+\s+([0-9a-f]+)\s+\[\s*(\d+)\]", line)
        if m:
            codes[int(m.group(1))] = (int(m.group(2), 16), int(m.group(3)))
    if len(codes) != 257:
        sys.exit("expected 257 Huffman symbols, found %d" % len(codes))
    return codes


def tree_nodes(codes):
    prefixes = set()
    for code, length in codes.values():
        for k in range(length):
            prefixes.add((code >> (length - 1 - k), k + 1))
    return len(prefixes) + 1  # plus the root


def c_string(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: gen_hpack.py RFC7541.txt")
    lines = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
    static = static_table(lines)
    codes = huffman_table(lines)

    out = []
    out.append("// Generated from RFC 7541 (HPACK) by tools/gen_hpack.py.")
    out.append("// Included by runtime/net.c only; not a standalone header.")
    out.append("")
    out.append("// Appendix A: the static table. Index 0 is unused.")
    out.append("#define HPACK_STATIC_COUNT 61")
    out.append("static const char *const HPACK_STATIC_NAME[HPACK_STATIC_COUNT + 1] = {")
    out.append("    NULL,")
    for i in range(1, 62):
        out.append('    "%s",' % c_string(static[i][0]))
    out.append("};")
    out.append("static const char *const HPACK_STATIC_VALUE[HPACK_STATIC_COUNT + 1] = {")
    out.append("    NULL,")
    for i in range(1, 62):
        out.append('    "%s",' % c_string(static[i][1]))
    out.append("};")
    out.append("")
    out.append("// Appendix B: canonical Huffman codes, MSB first.")
    out.append("#define HPACK_HUFF_SYMBOLS 257")
    out.append("#define HPACK_HUFF_NODES %d" % tree_nodes(codes))
    out.append("static const uint32_t HPACK_HUFF_CODE[HPACK_HUFF_SYMBOLS] = {")
    for i in range(257):
        code, _ = codes[i]
        out.append("    0x%x," % code)
    out.append("};")
    out.append("static const uint8_t HPACK_HUFF_LEN[HPACK_HUFF_SYMBOLS] = {")
    for i in range(257):
        _, length = codes[i]
        out.append("    %d," % length)
    out.append("};")
    out.append("")

    path = ROOT + "/runtime/hpack_tables.h"
    open(path, "w", encoding="utf-8").write("\n".join(out))
    print("wrote %s" % path)


if __name__ == "__main__":
    main()
