#!/usr/bin/env python3
"""Check `tandem objdump` against readelf on a foreign toolchain's object.

usage: elf-foreign-check.py <tandem> <object.o>

The object is one the host C compiler wrote (not ours): its section layout,
symbol table and relocation sections are whatever that toolchain emits. Every
section, symbol and relocation row our reader prints must agree with the
independent parser in GNU readelf.
"""
import re
import subprocess
import sys


def fail(msg):
    print(f"elf-foreign-check: FAIL: {msg}", file=sys.stderr)
    sys.exit(1)


def run(*cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        fail(f"{' '.join(cmd)} failed: {p.stderr.strip()}")
    return p.stdout


def parse_dump(text):
    sections = {}
    symbols = {}
    relocs = {}
    current = None
    sec_re = re.compile(
        r"^\s*\[(\d+)\] (\S+) type=(\S+) flags=(\S+) size=0x([0-9a-f]+) "
        r"align=(\d+) offset=0x([0-9a-f]+) link=(\d+) info=(\d+) entsize=(\d+)$")
    sym_re = re.compile(
        r"^\s*\[(\d+)\] (.*) type=(\S+) bind=(\S+) vis=(\S+) (\S+) "
        r"value=0x([0-9a-f]+) size=0x([0-9a-f]+)$")
    rel_hdr = re.compile(r"^  (\S+) target=(\S+):$")
    rel_re = re.compile(
        r"^\s+offset=0x([0-9a-f]+) type=(\S+) symbol=(\S*) addend=(-?\d+)$")
    for line in text.splitlines():
        m = sec_re.match(line)
        if m:
            sections[int(m.group(1))] = {
                "name": m.group(2), "type": m.group(3),
                "size": int(m.group(5), 16), "align": int(m.group(6)),
                "offset": int(m.group(7), 16),
            }
            continue
        m = sym_re.match(line)
        if m:
            name = m.group(2)
            where = m.group(6)
            symbols[int(m.group(1))] = {
                "name": name, "type": m.group(3), "bind": m.group(4),
                "vis": m.group(5), "where": where,
                "value": int(m.group(7), 16), "size": int(m.group(8), 16),
            }
            continue
        m = rel_hdr.match(line)
        if m:
            current = m.group(1)
            relocs[current] = []
            continue
        m = rel_re.match(line)
        if m and current is not None:
            relocs[current].append({
                "offset": int(m.group(1), 16), "type": m.group(2),
                "symbol": m.group(3), "addend": int(m.group(4)),
            })
    return sections, symbols, relocs


def main():
    if len(sys.argv) != 3:
        fail("usage: elf-foreign-check.py <tandem> <object.o>")
    tandem, obj = sys.argv[1], sys.argv[2]
    sections, symbols, relocs = parse_dump(run(tandem, "objdump", obj))

    # --- sections ---------------------------------------------------------
    real_sec = {}
    for line in run("readelf", "-SW", obj).splitlines():
        m = re.match(r"^\s*\[\s*(\d+)\]\s+(.*)$", line)
        if not m:
            continue
        i = int(m.group(1))
        if i == 0:
            continue
        toks = m.group(2).split()
        # name type addr off size es [flags] lk inf al
        real_sec[i] = {
            "name": toks[0], "type": toks[1],
            "offset": int(toks[3], 16), "size": int(toks[4], 16),
            "align": int(toks[-1]),
        }
    if len(sections) != len(real_sec) + 1:
        fail(f"section count: ours {len(sections) - 1} != readelf {len(real_sec)}")
    for i, r in real_sec.items():
        o = sections.get(i)
        if not o:
            fail(f"section {i} ({r['name']}) missing from our dump")
        for key in ("name", "type", "offset", "size", "align"):
            if o[key] != r[key]:
                fail(f"section {i} {key}: ours {o[key]!r} != readelf {r[key]!r}")

    # --- symbols ----------------------------------------------------------
    real_sym = {}
    for line in run("readelf", "-sW", obj).splitlines():
        m = re.match(
            r"^\s*(\d+):\s+([0-9a-f]+)\s+(\d+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s*(.*)$",
            line)
        if not m:
            continue
        ndx = m.group(7)
        real_sym[int(m.group(1))] = {
            "name": m.group(8).strip(),
            "type": m.group(4), "bind": m.group(5), "vis": m.group(6),
            "where": ndx if not ndx.isdigit() else int(ndx),
            "value": int(m.group(2), 16), "size": int(m.group(3)),
        }

    section_index = {}
    for i, sec in sections.items():
        section_index.setdefault(sec["name"], i)

    def our_where(sym):
        where = sym["where"]
        if where == "UNDEF":
            return "UND"
        if where.startswith("section="):
            return section_index.get(where[len("section="):], where)
        if where.isdigit():
            return int(where)
        return where

    def our_name(sym):
        name = sym["name"]
        if name == "(null)":
            return ""
        m = re.match(r"^\(section (.*)\)$", name)
        if m:
            return m.group(1)
        return name

    if len(symbols) != len(real_sym):
        fail(f"symbol count: ours {len(symbols)} != readelf {len(real_sym)}")
    for i, r in real_sym.items():
        o = symbols.get(i)
        if not o:
            fail(f"symbol {i} ({r['name']}) missing from our dump")
        ours = (our_name(o), o["type"], o["bind"], o["vis"], our_where(o),
                o["value"], o["size"])
        theirs = (r["name"], r["type"], r["bind"], r["vis"], r["where"],
                  r["value"], r["size"])
        if ours != theirs:
            fail(f"symbol {i}: ours {ours!r} != readelf {theirs!r}")

    # --- relocations ------------------------------------------------------
    real_rel = {}
    current = None
    for line in run("readelf", "-rW", obj).splitlines():
        m = re.match(r"^Relocation section '(.+?)' at offset 0x[0-9a-f]+ contains \d+ entr",
                     line)
        if m:
            current = m.group(1)
            real_rel[current] = []
            continue
        m = re.match(r"^([0-9a-f]{16})\s+([0-9a-f]{16})\s+(\S+)\s+([0-9a-f]{16})\s*(.*)$",
                     line)
        if m and current is not None:
            rest = m.group(5).strip()
            name, addend = "", 0
            if rest:
                # readelf prints the addend in hexadecimal without a 0x prefix.
                mm = re.match(r"^(?:(.*?)\s+)?([+-])\s+([0-9a-f]+)$", rest)
                if mm:
                    name = (mm.group(1) or "").strip()
                    addend = int(mm.group(3), 16) * (1 if mm.group(2) == "+" else -1)
            real_rel[current].append({
                "offset": int(m.group(1), 16), "type": m.group(3),
                "symbol": name, "addend": addend,
            })

    if set(relocs) != set(real_rel):
        fail(f"relocation sections: ours {sorted(relocs)} != readelf {sorted(real_rel)}")
    for name, rows in real_rel.items():
        ours_rows = relocs.get(name, [])
        if len(ours_rows) != len(rows):
            fail(f"{name}: ours {len(ours_rows)} entries != readelf {len(rows)}")
        for j, (o, r) in enumerate(zip(ours_rows, rows)):
            if o != r:
                fail(f"{name}[{j}]: ours {o!r} != readelf {r!r}")


if __name__ == "__main__":
    main()
