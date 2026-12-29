#!/usr/bin/env python3
"""Cross-check an ELF64 object against the writer's intended manifest.

usage: elf-crosscheck.py <object.o> <manifest.txt>

The manifest lines are emitted by tests/elf_test.c:
  S  name  type  flags  align  size
  Y  name  type  bind  section  value  size
  R  target-section  offset  type  symbol  addend

Sections, symbols and relocations are read back with GNU readelf and compared
in order. Section header link/info/entsize invariants that lld and tandem-ld
both rely on are checked as well.
"""
import re
import subprocess
import sys


def fail(msg):
    print(f"elf-crosscheck: FAIL: {msg}", file=sys.stderr)
    sys.exit(1)


def run_readelf(args, obj):
    try:
        return subprocess.run(
            ["readelf", *args, obj],
            check=True,
            capture_output=True,
            text=True,
        ).stdout
    except FileNotFoundError:
        print("elf-crosscheck: skip (readelf not installed)", file=sys.stderr)
        sys.exit(77)
    except subprocess.CalledProcessError as e:
        fail(f"readelf {' '.join(args)} failed: {e.stderr.strip()}")


def parse_sections(text):
    secs = []
    for line in text.splitlines():
        m = re.match(r"^\s*\[\s*(\d+)\]\s*(.*)$", line)
        if not m:
            continue
        rest = m.group(2)
        if int(m.group(1)) == 0:
            continue
        tok = rest.split()
        if len(tok) == 9:
            name, typ, addr, off, size, es, lk, inf, al = tok
            flg = ""
        elif len(tok) == 10:
            name, typ, addr, off, size, es, flg, lk, inf, al = tok
        else:
            fail(f"cannot parse section line: {line!r}")
        secs.append(
            {
                "index": int(m.group(1)),
                "name": name,
                "type": typ,
                "flags": flg,
                "off": int(off, 16),
                "size": int(size, 16),
                "entsize": int(es, 16),
                "link": int(lk),
                "info": int(inf),
                "align": int(al),
            }
        )
    if not secs:
        fail("readelf listed no sections")
    return secs


def parse_symbols(text, secs):
    by_index = {s["index"]: s["name"] for s in secs}
    syms = []
    in_table = False
    for line in text.splitlines():
        if "Symbol table '.symtab'" in line:
            in_table = True
            continue
        if not in_table:
            continue
        if line.startswith("   Num:") or not line.strip():
            continue
        m = re.match(
            r"^\s*(\d+):\s+([0-9a-fA-F]+)\s+(\d+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s*(.*)$",
            line,
        )
        if not m:
            continue
        num = int(m.group(1))
        value = int(m.group(2), 16)
        size = int(m.group(3))
        typ = m.group(4)
        bind = m.group(5)
        ndx = m.group(7)
        name = m.group(8).strip()
        if ndx.isdigit():
            ndx = by_index.get(int(ndx), f"#{ndx}")
        if num == 0:
            if (value, size, typ, bind, ndx, name) != (0, 0, "NOTYPE", "LOCAL", "UND", ""):
                fail(f"null symbol is not zeroed: {line!r}")
            continue
        syms.append(
            {
                "num": num,
                "name": name,
                "type": typ,
                "bind": bind,
                "section": ndx,
                "value": value,
                "size": size,
            }
        )
    return syms


def parse_relocs(text):
    rels = []
    current = None
    for line in text.splitlines():
        m = re.match(r"^Relocation section '\.rela(\S+)' at offset", line)
        if m:
            current = m.group(1)
            continue
        m = re.match(
            r"^([0-9a-fA-F]{16})\s+([0-9a-fA-F]{16})\s+(R_X86_64_\S+)\s+([0-9a-fA-F]{16})\s+(.+)$",
            line,
        )
        if not m:
            continue
        if current is None:
            fail(f"relocation line outside a section: {line!r}")
        offset = int(m.group(1), 16)
        typ = m.group(3)
        tail = m.group(5).strip()
        mm = re.match(r"^(.*?)\s+([+-])\s+(\w+)$", tail)
        if not mm:
            fail(f"cannot parse relocation addend: {line!r}")
        name = mm.group(1).strip()
        addend = int(mm.group(3), 0)
        if mm.group(2) == "-":
            addend = -addend
        rels.append(
            {
                "section": current,
                "offset": offset,
                "type": typ,
                "symbol": name,
                "addend": addend,
            }
        )
    return rels


def main():
    if len(sys.argv) != 3:
        fail("usage: elf-crosscheck.py <object.o> <manifest.txt>")
    obj, manifest_path = sys.argv[1], sys.argv[2]

    want_secs, want_syms, want_rels = [], [], []
    with open(manifest_path) as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line:
                continue
            parts = line.split("\t")
            if parts[0] == "S":
                name, typ, flags, align, size = parts[1:]
                want_secs.append(
                    {
                        "name": name,
                        "type": typ,
                        "flags": flags,
                        "align": int(align),
                        "size": None if size == "*" else int(size),
                    }
                )
            elif parts[0] == "Y":
                name, typ, bind, sec, value, size = parts[1:]
                want_syms.append(
                    {
                        "name": name,
                        "type": typ,
                        "bind": bind,
                        "section": sec,
                        "value": int(value),
                        "size": int(size),
                    }
                )
            elif parts[0] == "R":
                sec, off, typ, sym, addend = parts[1:]
                want_rels.append(
                    {
                        "section": sec,
                        "offset": int(off),
                        "type": typ,
                        "symbol": sym,
                        "addend": int(addend),
                    }
                )
            else:
                fail(f"unknown manifest line: {line!r}")

    header = run_readelf(["-h"], obj)
    for needle in (
        "ELF64",
        "little endian",
        "REL (Relocatable file)",
        "Advanced Micro Devices X86-64",
    ):
        if needle not in header:
            fail(f"header lacks {needle!r}")

    secs = parse_sections(run_readelf(["-SW"], obj))
    got_by_name = {s["name"]: s for s in secs}
    if [s["name"] for s in secs] != [s["name"] for s in want_secs]:
        fail(
            "section list mismatch:\n  got:  "
            + ", ".join(s["name"] for s in secs)
            + "\n  want: "
            + ", ".join(s["name"] for s in want_secs)
        )
    for want, got in zip(want_secs, secs):
        for field in ("type", "flags", "align"):
            if want[field] != got[field]:
                fail(
                    f"section {want['name']}: {field} {got[field]!r}, "
                    f"expected {want[field]!r}"
                )
        if want["size"] is not None and want["size"] != got["size"]:
            fail(
                f"section {want['name']}: size {got['size']}, expected {want['size']}"
            )

    symtab = got_by_name.get(".symtab")
    strtab = got_by_name.get(".strtab")
    if not symtab or not strtab:
        fail("missing .symtab or .strtab")
    if symtab["link"] != strtab["index"]:
        fail(f".symtab sh_link {symtab['link']}, expected .strtab {strtab['index']}")
    if symtab["entsize"] != 24:
        fail(f".symtab sh_entsize {symtab['entsize']}, expected 24")
    first_global = 1 + sum(1 for s in want_syms if s["bind"] == "LOCAL")
    if symtab["info"] != first_global:
        fail(
            f".symtab sh_info {symtab['info']}, expected first non-local index "
            f"{first_global}"
        )
    for s in secs:
        if s["name"].startswith(".rela."):
            target = s["name"][len(".rela"):]
            if target not in got_by_name:
                fail(f"{s['name']} targets missing section {target}")
            if s["link"] != symtab["index"]:
                fail(f"{s['name']} sh_link {s['link']}, expected .symtab {symtab['index']}")
            if s["info"] != got_by_name[target]["index"]:
                fail(
                    f"{s['name']} sh_info {s['info']}, expected {target} index "
                    f"{got_by_name[target]['index']}"
                )
            if s["entsize"] != 24:
                fail(f"{s['name']} sh_entsize {s['entsize']}, expected 24")

    syms = parse_symbols(run_readelf(["-sW"], obj), secs)
    if len(syms) != len(want_syms):
        fail(f"symbol count {len(syms)}, expected {len(want_syms)}")
    for i, (want, got) in enumerate(zip(want_syms, syms)):
        for field in ("name", "type", "bind", "section", "value", "size"):
            if want[field] != got[field]:
                fail(
                    f"symbol #{i + 1}: {field} {got[field]!r}, "
                    f"expected {want[field]!r} (got {got})"
                )

    rels = parse_relocs(run_readelf(["-rW"], obj))
    if len(rels) != len(want_rels):
        fail(f"relocation count {len(rels)}, expected {len(want_rels)}")
    for i, (want, got) in enumerate(zip(want_rels, rels)):
        for field in ("section", "offset", "type", "symbol", "addend"):
            if want[field] != got[field]:
                fail(
                    f"relocation #{i}: {field} {got[field]!r}, "
                    f"expected {want[field]!r}"
                )

    print(
        f"elf-crosscheck: {len(secs)} sections, {len(syms)} symbols, "
        f"{len(rels)} relocations match"
    )


if __name__ == "__main__":
    main()
