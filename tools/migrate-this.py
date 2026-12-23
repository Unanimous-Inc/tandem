#!/usr/bin/env python3
"""Rewrite every `this` in tandem sources to the named receiver.

A class member's receiver is its first parameter when that parameter's type is
the declaring class: the body writes that name, and no keyword stands for it.
For each class in a file:
  * every instance member gets `self: <Class>` as its first parameter;
  * `this` in a member body becomes `self`, or the class name in a static
    member, where there is no instance to name;
  * a `this` inside a nested function becomes a local alias `recv` that the
    member binds to `self` at the top of its body (a nested function cannot
    see the receiver, which is a parameter of the member).
"""
import sys

VALUE_END = {")", "]", "}"}


def tokenize(src):
    toks = []
    i, n = 0, len(src)

    def prev_is_value():
        if not toks:
            return False
        k, t, _, _ = toks[-1]
        if k in ("id", "num", "str", "tpl", "regex"):
            return not (k == "id" and t in ("return", "typeof", "in", "of", "case",
                                             "new", "throw", "await", "yield", "else", "do"))
        return t in VALUE_END or t in ("++", "--")

    while i < n:
        c = src[i]
        if c in " \t\r\n":
            i += 1
            continue
        if src.startswith("//", i):
            j = src.find("\n", i)
            i = n if j < 0 else j
            continue
        if src.startswith("/*", i):
            j = src.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        if c in "'\"":
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == "\\" else 1
            toks.append(("str", src[i:j + 1], i, j + 1))
            i = j + 1
            continue
        if c == "`":
            j = i + 1
            while j < n and src[j] != "`":
                if src[j] == "\\":
                    j += 2
                    continue
                if src.startswith("${", j):
                    depth = 1
                    j += 2
                    while j < n and depth:
                        if src[j] == "{":
                            depth += 1
                        elif src[j] == "}":
                            depth -= 1
                        elif src[j] in "'\"":
                            q = src[j]
                            j += 1
                            while j < n and src[j] != q:
                                j += 2 if src[j] == "\\" else 1
                        j += 1
                    continue
                j += 1
            toks.append(("tpl", src[i:j + 1], i, j + 1))
            i = j + 1
            continue
        if c == "/" and not prev_is_value():
            j = i + 1
            in_class = False
            while j < n and src[j] != "\n":
                if src[j] == "\\":
                    j += 2
                    continue
                if src[j] == "[":
                    in_class = True
                elif src[j] == "]":
                    in_class = False
                elif src[j] == "/" and not in_class:
                    j += 1
                    break
                j += 1
            while j < n and src[j].isalpha():
                j += 1
            toks.append(("regex", src[i:j], i, j))
            i = j
            continue
        if c.isalpha() or c == "_":
            j = i
            while j < n and (src[j].isalnum() or src[j] == "_"):
                j += 1
            toks.append(("id", src[i:j], i, j))
            i = j
            continue
        if c.isdigit():
            j = i
            while j < n and (src[j].isalnum() or src[j] in "._"):
                if src[j] == "." and not (j + 1 < n and src[j + 1].isdigit()):
                    break
                j += 1
            toks.append(("num", src[i:j], i, j))
            i = j
            continue
        for op in ("...", "===", "!==", "=>", "&&", "||", "??", "++", "--", "+=",
                   "-=", "*=", "/=", "%=", "==", "!=", "<=", ">=", "<<", ">>", "**", "?."):
            if src.startswith(op, i):
                toks.append(("op", op, i, i + len(op)))
                i += len(op)
                break
        else:
            toks.append(("punc", c, i, i + 1))
            i += 1
    return toks


def match_brackets(toks):
    stack = []
    match = {}
    for i, (k, t, s, e) in enumerate(toks):
        if t in ("(", "[", "{") and k in ("punc", "op"):
            stack.append(i)
        elif t in (")", "]", "}") and k in ("punc", "op"):
            if stack:
                o = stack.pop()
                match[o] = i
                match[i] = o
    return match


class Class:
    def __init__(self, name, tparams, body_open, body_close):
        self.name = name
        self.tparams = tparams
        self.body_open = body_open
        self.body_close = body_close


def class_decls(toks, match):
    out = []
    for i, (k, t, s, e) in enumerate(toks):
        if k == "id" and t == "class":
            j = i + 1
            if j >= len(toks) or toks[j][0] != "id":
                continue
            name = toks[j][1]
            j += 1
            tparams = []
            if j < len(toks) and toks[j][1] == "<":
                depth = 0
                while j < len(toks):
                    if toks[j][1] == "<":
                        depth += 1
                    elif toks[j][1] == ">":
                        depth -= 1
                        if depth == 0:
                            break
                    elif depth == 1 and toks[j][0] == "id":
                        tparams.append(toks[j][1])
                    j += 1
                j += 1
            while j < len(toks) and toks[j][1] != "{":
                j += 1
            if j >= len(toks) or j not in match:
                continue
            out.append(Class(name, tparams, j, match[j]))
    return out


def find_members(toks, match, cls):
    members = []
    i = cls.body_open + 1
    while i < cls.body_close:
        j = i
        static = False
        abstract = False
        while j < cls.body_close and toks[j][0] == "id" and toks[j][1] in (
            "static", "abstract", "private", "protected", "public", "readonly"
        ):
            if toks[j][1] == "static":
                static = True
            if toks[j][1] == "abstract":
                abstract = True
            j += 1
        if j < cls.body_close and toks[j][1] == "*":
            j += 1
        if j + 1 < cls.body_close and toks[j][0] == "id" and toks[j][1] in ("get", "set") \
           and toks[j + 1][0] == "id":
            j += 1
        if j + 1 < cls.body_close and toks[j][0] == "id" and toks[j][1] == "async" \
           and toks[j + 1][0] == "id":
            j += 1
        if j >= cls.body_close or toks[j][0] != "id":
            while j < cls.body_close and toks[j][1] != ";":
                if toks[j][1] in ("(", "[", "{") and j in match:
                    j = match[j]
                j += 1
            i = max(j, i) + 1
            continue
        name = toks[j][1]
        j += 1
        while j < cls.body_close and toks[j][1] == "?":
            j += 1
        if j < cls.body_close and toks[j][1] == "<":
            depth = 0
            while j < cls.body_close:
                if toks[j][1] == "<":
                    depth += 1
                elif toks[j][1] == ">":
                    depth -= 1
                    if depth == 0:
                        break
                j += 1
            j += 1
        if j >= cls.body_close or toks[j][1] != "(":
            while j < cls.body_close and toks[j][1] != ";":
                if toks[j][1] in ("(", "[", "{") and j in match:
                    j = match[j]
                j += 1
            i = max(j, i) + 1
            continue
        p_open = j
        p_close = match[j]
        j = p_close + 1
        while j < cls.body_close and toks[j][1] not in ("{", ";"):
            if toks[j][1] in ("(", "[", "<") and j in match:
                j = match[j]
            j += 1
        if toks[j][1] == "{":
            b_open, b_close = j, match[j]
        else:
            b_open, b_close = None, None
        members.append({"name": name, "static": static, "abstract": abstract,
                        "p_open": p_open, "p_close": p_close,
                        "b_open": b_open, "b_close": b_close})
        i = (b_close + 1) if b_close is not None else (j + 1)
    return members


def nested_fn_ranges(toks, match, b_open, b_close):
    ranges = []
    i = b_open + 1
    while i < b_close:
        k, t, s, e = toks[i]
        if k == "id" and t == "fn":
            j = i + 1
            if j < b_close and toks[j][0] == "id":
                j += 1
            if j < b_close and toks[j][1] == "<":
                depth = 0
                while j < b_close:
                    if toks[j][1] == "<":
                        depth += 1
                    elif toks[j][1] == ">":
                        depth -= 1
                        if depth == 0:
                            break
                    j += 1
                j += 1
            if j < b_close and toks[j][1] == "(" and j in match:
                j = match[j] + 1
                while j < b_close and toks[j][1] != "{":
                    j += 1
                if j < b_close and toks[j][1] == "{" and j in match:
                    ranges.append((j, match[j]))
                    i = match[j] + 1
                    continue
        if t == "=>":
            j = i + 1
            if j < b_close and toks[j][1] == "{" and j in match:
                ranges.append((j, match[j]))
                i = match[j] + 1
                continue
            while j < b_close:
                if toks[j][1] in ("(", "[", "{") and j in match:
                    j = match[j] + 1
                    continue
                if toks[j][1] in (",", ";", ")", "]", "}"):
                    break
                j += 1
            ranges.append((i, j - 1))
            i = j
            continue
        i += 1
    return ranges


def in_ranges(idx, ranges):
    for a, b in ranges:
        if a < idx < b:
            return True
    return False


def class_type(cls):
    if cls.tparams:
        return cls.name + "<" + ", ".join(cls.tparams) + ">"
    return cls.name


def self_param(cls):
    return "self: " + class_type(cls)


def unique_alias(toks, body):
    names = set(t[1] for t in toks[body[0]:body[1]] if t[0] == "id")
    alias = "recv"
    while alias in names:
        alias += "_"
    return alias


def innermost_class(classes, idx):
    best = None
    for c in classes:
        if c.body_open < idx < c.body_close:
            if best is None or c.body_open > best.body_open:
                best = c
    return best


def migrate_file(path, dry=False):
    src = open(path, encoding="utf-8").read()
    toks = tokenize(src)
    match = match_brackets(toks)
    classes = class_decls(toks, match)
    edits = []
    stats = {"receivers": 0, "this": 0, "aliases": 0, "static": 0}
    covered = set()
    for cls in classes:
        for m in find_members(toks, match, cls):
            ins = self_param(cls)
            if m["p_close"] > m["p_open"] + 1:
                ins += ", "
            if m["b_open"] is None:
                if not m["static"]:
                    edits.append((toks[m["p_open"]][3], toks[m["p_open"]][3], ins))
                    stats["receivers"] += 1
                continue
            body = (m["b_open"], m["b_close"])
            body_this = [i for i in range(body[0] + 1, body[1])
                         if toks[i][0] == "id" and toks[i][1] == "this"
                         and innermost_class(classes, i) is cls]
            nested = nested_fn_ranges(toks, match, body[0], body[1])
            nested_this = [i for i in body_this if in_ranges(i, nested)]
            direct_this = [i for i in body_this if i not in nested_this]
            if not m["static"]:
                edits.append((toks[m["p_open"]][3], toks[m["p_open"]][3], ins))
                stats["receivers"] += 1
            if m["static"]:
                for i in body_this:
                    edits.append((toks[i][2], toks[i][3], cls.name))
                    stats["this"] += 1
                    stats["static"] += 1
                    covered.add(i)
            else:
                for i in direct_this:
                    edits.append((toks[i][2], toks[i][3], "self"))
                    stats["this"] += 1
                    covered.add(i)
                if nested_this:
                    alias = unique_alias(toks, body)
                    for i in nested_this:
                        edits.append((toks[i][2], toks[i][3], alias))
                        stats["this"] += 1
                        covered.add(i)
                    pos = toks[body[0]][3]
                    hpos = toks[m["p_open"]][2]
                    line_start = src.rfind("\n", 0, hpos) + 1
                    k = line_start
                    while k < len(src) and src[k] in " \t":
                        k += 1
                    indent = src[line_start:k] + "  "
                    edits.append((pos, pos, "\n" + indent + "const %s: %s = self;" % (alias, class_type(cls))))
                    stats["aliases"] += 1
    unplaced = [(src.count("\n", 0, toks[i][2]) + 1, toks[i][1])
                for i, t in enumerate(toks)
                if t[0] == "id" and t[1] == "this" and i not in covered
                and innermost_class(classes, i) is not None]
    if not edits:
        return stats, unplaced
    edits.sort(key=lambda e: (e[0], e[1]), reverse=True)
    out = src
    last_start = None
    for s, e, rep in edits:
        if last_start is not None and e > last_start:
            raise SystemExit("overlapping edits in %s at %d" % (path, s))
        out = out[:s] + rep + out[e:]
        last_start = s
    if not dry and not unplaced:
        open(path, "w", encoding="utf-8").write(out)
    return stats, unplaced


def main():
    dry = "--dry" in sys.argv
    files = [a for a in sys.argv[1:] if not a.startswith("--")]
    total = {"receivers": 0, "this": 0, "aliases": 0, "static": 0}
    bad = 0
    for f in files:
        try:
            stats, unplaced = migrate_file(f, dry)
        except SystemExit as e:
            print("ERROR", e)
            bad += 1
            continue
        for k in total:
            total[k] += stats[k]
        if unplaced:
            bad += 1
            print("%s: this left unplaced: %r" % (f, unplaced))
    print("files:", len(files), "edits:", total, "files needing attention:", bad)


if __name__ == "__main__":
    main()
