#!/usr/bin/env python3
"""Generates runtime/unicode_tables.h from Python's Unicode database.

The table covers the Grapheme_Cluster_Break properties whose data is large
and mechanical: Extend (Mn + Me + other extenders), SpacingMark (Mc, minus
the extenders) and Control (Cc/Cf/Cs/Zl/Zp, minus ZWJ and the Prepend set,
which are handled by name in the runtime). The remaining properties (Hangul,
regional indicators, Prepend, Extended_Pictographic, CR/LF) are small fixed
sets written by hand in runtime/core.c.

Script properties and simple case folding come from UCD files that Python's
unicodedata does not carry. Fetch them for the same Unicode version as the
interpreter (python3 -c "import unicodedata; print(unicodedata.unidata_version)"):

    curl -O https://www.unicode.org/Public/16.0.0/ucd/Scripts.txt
    curl -O https://www.unicode.org/Public/16.0.0/ucd/CaseFolding.txt

Run from the repository root, with both files present:

    python3 tools/gen_unicode.py [Scripts.txt [CaseFolding.txt]]

Without it the run stops with an error rather than silently writing a header
with no script tables.
"""

import os
import sys
import unicodedata

OUT = "runtime/unicode_tables.h"
SCRIPTS = ["Latin", "Greek", "Cyrillic", "Arabic", "Hebrew", "Han"]


def ranges(pred):
    out = []
    start = None
    prev = None
    for cp in range(0x110000):
        ok = pred(cp)
        if ok and start is None:
            start = cp
        if not ok and start is not None:
            out.append((start, prev))
            start = None
        if ok:
            prev = cp
    if start is not None:
        out.append((start, prev))
    return out


def cat(cp):
    return unicodedata.category(chr(cp))


# General categories used by \p{...}. One-letter names are a major class
# (every category that starts with it), two-letter names are exact.
CATEGORIES = ["L", "Lu", "Ll", "Lt", "Lm", "Lo", "M", "Mn", "Mc", "Me",
              "N", "Nd", "Nl", "No", "P", "Pc", "Pd", "Ps", "Pe", "Pi",
              "Pf", "Po", "S", "Sm", "Sc", "Sk", "So", "Z", "Zs", "Zl",
              "Zp", "C", "Cc", "Cf", "Co", "Cs"]

BINARY = {
    "White_Space": lambda cp: cat(cp) in ("Zs", "Zl", "Zp")
    or cp in (0x9, 0xA, 0xB, 0xC, 0xD, 0x85),
    "Alphabetic": lambda cp: cat(cp).startswith("L") or cat(cp) == "Nl",
    "Uppercase": lambda cp: cat(cp) == "Lu",
    "Lowercase": lambda cp: cat(cp) == "Ll",
    "Assigned": lambda cp: cat(cp) != "Cn",
    "ASCII": lambda cp: cp <= 0x7F,
    "Hex_Digit": lambda cp: chr(cp) in "0123456789abcdefABCDEF",
}


# Formats and separators that are Prepend, not Control.
PREPEND = [(0x600, 0x605), (0x6DD, 0x6DD), (0x70F, 0x70F), (0x890, 0x891),
           (0x8E2, 0x8E2), (0xD4E, 0xD4E), (0x110BD, 0x110BD), (0x110CD, 0x110CD),
           (0x111C2, 0x111C3), (0x1193F, 0x1193F), (0x11941, 0x11941),
           (0x11A3A, 0x11A3A), (0x11A84, 0x11A89), (0x11D46, 0x11D46),
           (0x11F02, 0x11F02)]


def is_prepend(cp):
    return any(a <= cp <= b for a, b in PREPEND)


extend = ranges(lambda cp: cat(cp) in ("Mn", "Me") or 0x1F3FB <= cp <= 0x1F3FF
                or 0xE0020 <= cp <= 0xE007F or cp == 0x200C)
spacing = ranges(lambda cp: cat(cp) == "Mc")
control = ranges(lambda cp: cat(cp) in ("Cc", "Cf", "Cs", "Zl", "Zp")
                 and cp != 0x200D and not is_prepend(cp))


def table(name, rs):
    lines = [f"static const uint32_t {name}[][2] = {{"]
    row = []
    for a, b in rs:
        row.append(f"{{0x{a:X}, 0x{b:X}}}")
        if len(row) == 6:
            lines.append("    " + ", ".join(row) + ",")
            row = []
    if row:
        lines.append("    " + ", ".join(row) + ",")
    lines.append("};")
    return "\n".join(lines)


def script_ranges(path):
    """Scripts.txt -> {script: [(lo, hi)]} for the scripts we publish."""
    out = {name: [] for name in SCRIPTS}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            field_range, _, field_name = line.partition(";")
            name = field_name.strip()
            if name not in out:
                continue
            a, _, b = field_range.strip().partition("..")
            lo = int(a, 16)
            hi = int(b, 16) if b else lo
            out[name].append((lo, hi))
    return out


def fold_pairs(path):
    """CaseFolding.txt -> [(cp, folded)] for the simple (C and S) mappings."""
    pairs = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [x.strip() for x in line.split(";")]
            if len(fields) < 3 or fields[1] not in ("C", "S"):
                continue
            cp, folded = int(fields[0], 16), int(fields[2], 16)
            if cp != folded:
                pairs.append((cp, folded))
    pairs.sort()
    return pairs


def upper_pairs():
    """[(cp, upper)] for the characters whose uppercase is one other code point.

    JavaScript canonicalises a character under `i` by uppercasing it and, when
    that is more than one code point, keeping the character itself, so a
    literal does not fold the way a property does: `/k/i` does not match the
    Kelvin sign, and `/ß/i` does not match "ẞ". That is upper case, not case
    folding, and unicodedata has no simple-uppercase table of its own.
    """
    pairs = []
    for cp in range(0x110000):
        u = chr(cp).upper()
        if len(u) == 1 and ord(u) != cp:
            pairs.append((cp, ord(u)))
    return pairs


scripts_path = sys.argv[1] if len(sys.argv) > 1 else "Scripts.txt"
folding_path = sys.argv[2] if len(sys.argv) > 2 else "CaseFolding.txt"
for path in (scripts_path, folding_path):
    if not os.path.exists(path):
        sys.exit(f"{path} is missing: fetch the UCD file for Unicode "
                 f"{unicodedata.unidata_version} and pass its path")
scripts = script_ranges(scripts_path)
folds = fold_pairs(folding_path)

with open(OUT, "w") as f:
    f.write("// Generated by tools/gen_unicode.py from Python's Unicode "
            "database.\n// Do not edit by hand.\n\n")
    f.write(table("unicode_extend_ranges", extend) + "\n\n")
    f.write(table("unicode_spacing_ranges", spacing) + "\n\n")
    f.write(table("unicode_control_ranges", control) + "\n\n")

    # General categories and binary properties for regular expressions.
    registry = []
    for code in CATEGORIES:
        rs = ranges(lambda cp, code=code: cat(cp) == code
                    if len(code) == 2 else cat(cp).startswith(code))
        name = "unicode_cat_" + code
        registry.append((code, name))
        f.write(table(name, rs) + "\n\n")
    for name, pred in BINARY.items():
        tbl = "unicode_bin_" + name.replace("-", "_")
        registry.append((name, tbl))
        f.write(table(tbl, ranges(pred)) + "\n\n")
    for name in SCRIPTS:
        tbl = "unicode_script_" + name
        registry.append(("Script=" + name, tbl))
        f.write(table(tbl, scripts[name]) + "\n\n")

    # Simple case folding, both directions: by code point, and by the code point
    # it folds to, so a character finds every character that shares its fold.
    f.write("typedef struct {\n    uint32_t cp;\n    uint32_t fold;\n} UnicodeFold;\n\n")
    def fold_table(name, rows):
        lines = [f"static const UnicodeFold {name}[] = {{"]
        row = []
        for cp, folded in rows:
            row.append(f"{{0x{cp:X}, 0x{folded:X}}}")
            if len(row) == 4:
                lines.append("    " + ", ".join(row) + ",")
                row = []
        if row:
            lines.append("    " + ", ".join(row) + ",")
        lines.append("};")
        return "\n".join(lines)
    f.write(fold_table("unicode_folds", folds) + "\n\n")
    f.write(fold_table("unicode_folds_by_result",
                       sorted(folds, key=lambda r: (r[1], r[0]))) + "\n\n")

    # Upper case, which is what a literal folds by under `i`; see upper_pairs.
    # The second table is the same pairs ordered by the upper form, so a class
    # given one code point can find every member of its upper-case class.
    upper = upper_pairs()
    f.write(fold_table("unicode_upper", upper) + "\n\n")
    f.write(fold_table("unicode_upper_by_result",
                       sorted(upper, key=lambda r: (r[1], r[0]))) + "\n\n")

    f.write("typedef struct {\n")
    f.write("    const char *name;\n")
    f.write("    const uint32_t (*ranges)[2];\n")
    f.write("    uint32_t count;\n")
    f.write("} UnicodePropRange;\n\n")
    f.write("static const UnicodePropRange unicode_props[] = {\n")
    for name, tbl in registry:
        f.write(f'    {{"{name}", {tbl}, '
                f'(uint32_t)(sizeof({tbl}) / sizeof({tbl}[0]))}},\n')
    f.write("};\n")
print(f"wrote {OUT}")
