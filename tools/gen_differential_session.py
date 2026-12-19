#!/usr/bin/env python3
"""Run one randomised differential session against node.

A differential case (tests/differential/) pins the expressions someone thought
to write down. This tool generates the ones nobody thought of: a seeded program
of date, number and string expressions, the same source through Tandem and
through node, and a byte-for-byte diff of the two stdouts. Every disagreement it
reports is a real divergence or a real bug; the session that found the two Date
component defects and the daylight-time reading was one of these.

    tools/gen_differential_session.py --seed 7

The seed is printed, and it is the whole session: the same seed regenerates the
same expressions on any machine, so a bug found at 03:00 can be re-run at noon.
The generated files are left in the session directory for the commit message or
the case that follows.

    tools/gen_differential_session.py --seed 7 --keep /tmp/session-7
    tools/gen_differential_session.py --seed 3 --count 400 --zone Europe/Berlin

Exit status is 0 when both sides agree, 1 when they do not (the diff is printed),
and 2 when node or the built compiler is missing.
"""

import argparse
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The zone's name in the parenthesis of a local reading is the divergence the
# runtime already records (an abbreviation here, the long name in the reference),
# so both sides cut it before printing: a session should fail on a value, not on
# a difference the docs already carry.
TANDEM_HEADER = (
    'fn line(k: string, v: string): void { println(k + "=" + v); }\n'
    'fn localtext(d: Date): string {\n'
    '  const s = d.toString();\n'
    '  const at = s.indexOf(" (");\n'
    '  return at < 0 ? s : s.slice(0, at);\n'
    '}\n'
)
NODE_HEADER = (
    'const line = (k, v) => console.log(k + "=" + v);\n'
    'const localtext = (d) => { const s = d.toString(); const at = s.indexOf(" (");'
    ' return at < 0 ? s : s.slice(0, at); };\n'
)

# Hand-picked epochs, because the interesting dates are the ones a calendar makes
# special: the epoch itself, a leap day, the end of the 32-bit range, the largest
# time value a double names exactly, and the year 9999.
FIXED_EPOCHS = [
    0, -1, 1, 86399999, 86400000, -86400001, 1700000000123, 1709164800000,
    1234567890123, 4102444800000, 253402300799999, -62135596800000, 8.64e14 - 1,
    1e12 + 7, 7258118400000,
]


def date_lines(rng, count):
    lines = []
    for epoch in FIXED_EPOCHS:
        tag = str(epoch).replace(".", "_").replace("-", "n")
        lines.append(f'line("iso {tag}", new Date({epoch}).toISOString());')
        lines.append(f'line("utcstr {tag}", new Date({epoch}).toUTCString());')
        lines.append(
            'line("fields %s", [%s].join(","));'
            % (
                tag,
                ",".join(
                    f"new Date({epoch}).{getter}()"
                    for getter in (
                        "getUTCFullYear",
                        "getUTCMonth",
                        "getUTCDate",
                        "getUTCHours",
                        "getUTCMinutes",
                        "getUTCSeconds",
                        "getUTCMilliseconds",
                        "getUTCDay",
                    )
                ),
            )
        )
    for i in range(count // 5):
        days = rng.randint(-100000, 100000)
        epoch = days * 86400000 + rng.randint(0, 86399999)
        tag = f"r{i}"
        lines.append(f'line("iso {tag}", new Date({epoch}).toISOString());')
        lines.append(
            'line("parts %s", new Date(%d).getUTCFullYear() + ":" + '
            "new Date(%d).getUTCMonth() + \":\" + new Date(%d).getUTCDate());"
            % (tag, epoch, epoch, epoch)
        )
        # Local readings carry the zone, so a session in a zone with a
        # transition exercises the local calendar too.
        lines.append(f'line("local {tag}", localtext(new Date({epoch})));')
        lines.append(f'line("offset {tag}", String(new Date({epoch}).getTimezoneOffset()));')
    return lines


def number_lines(rng, count):
    lines = []
    for i in range(count // 5):
        value = round(rng.uniform(-1e6, 1e6), rng.randint(0, 6))
        lines.append(f'line("num {i}", String({value}));')
        lines.append(f'line("fix {i}", ({value}).toFixed({rng.randint(0, 6)}));')
        lines.append(f'line("prec {i}", ({value}).toPrecision({rng.randint(1, 10)}));')
        lines.append(f'line("exp {i}", ({value}).toExponential({rng.randint(0, 6)}));')
    return lines


def string_lines(rng, count):
    pieces = ["a", "B", "x", " ", "-", "1", "z", "\\u00e9", "\\u00df", "."]
    lines = []
    for i in range(count // 5):
        word = "".join(rng.choice(pieces) for _ in range(rng.randint(1, 8)))
        lines.append(f'line("upper {i}", "{word}".toUpperCase());')
        lines.append(f'line("slash {i}", "{word}".split("-").join("|"));')
        lines.append(f'line("trim {i}", "[" + "{word}".trim() + "]");')
        lines.append(f'line("find {i}", String("{word}".indexOf("a")));')
    return lines


def collection_lines(rng, count):
    lines = []
    for i in range(count // 6):
        size = rng.randint(1, 5)
        keys = [rng.randint(-20, 20) for _ in range(size)]
        lines.append(
            'const m%d = new Map();' % i
        )
        for k in keys:
            lines.append('m%d.set(%d, %d);' % (i, k, k * 3))
        lines.append('line("map %d", JSON.stringify(Array.from(m%d)));' % (i, i))
        lines.append('line("maphas %d", String(m%d.has(%d)));' % (i, i, keys[0]))
        lines.append('line("mapget %d", String(m%d.get(%d)));' % (i, i, keys[-1]))
        vals = [rng.randint(-20, 20) for _ in range(size)]
        lines.append(
            'const s%d = new Set([%s]);' % (i, ",".join(str(v) for v in vals))
        )
        lines.append('line("set %d", JSON.stringify(Array.from(s%d)));' % (i, i))
        lines.append('line("setsize %d", String(s%d.size));' % (i, i))
    return lines


def regex_lines(rng, count):
    lines = []
    alphabet = "ab1-_.Z"
    for i in range(count // 6):
        word = "".join(rng.choice(alphabet) for _ in range(rng.randint(2, 9)))
        # The members a match answers, not the JSON of the whole value: its JSON
        # shape is the `Result` tag divergence the docs record, and a session
        # should fail on a value rather than on that difference.
        lines.append(
            'const mm%d = "%s".match(/[a-z]+/);' % (i, word)
        )
        lines.append(
            'line("match %d", (mm%d === null ? "null" : mm%d[0] + "|" + String(mm%d.index) + "|" + String(mm%d.length)));'
            % (i, i, i, i, i)
        )
        lines.append(r'const ee%d = /(\w)(\w)/.exec("%s");' % (i, word))
        lines.append(
            r'line("exec %d", (ee%d === null ? "null" : ee%d[0] + "|" + String(ee%d[1]) + "|" + String(ee%d[2]) + "|" + String(ee%d.index)));'
            % (i, i, i, i, i, i)
        )
        lines.append('line("test %d", String(/^[a-z]+$/.test("%s")));' % (i, word))
        lines.append('line("splitre %d", JSON.stringify("%s".split(/[._-]/)));' % (i, word))
        lines.append(
            'line("repl %d", "%s".replace(/[a-z]+/, "X"));' % (i, word)
        )
        lines.append(
            'line("searchre %d", String("%s".search(/[0-9]/)));' % (i, word)
        )
    return lines


def arrayjson_lines(rng, count):
    lines = []
    for i in range(count // 6):
        nums = [rng.randint(-50, 50) for _ in range(rng.randint(1, 6))]
        joined = ",".join(str(v) for v in nums)
        lines.append('const a%d = [%s];' % (i, joined))
        lines.append('line("join %d", a%d.join("-"));' % (i, i))
        lines.append('line("slice %d", JSON.stringify(a%d.slice(1)));' % (i, i))
        lines.append('line("indexof %d", String(a%d.indexOf(%d)));' % (i, i, nums[0]))
        lines.append('line("sortcmp %d", JSON.stringify(a%d.slice().sort((x, y) => x - y)));' % (i, i))
        lines.append('line("filter %d", JSON.stringify(a%d.filter((x) => x %% 2 === 0)));' % (i, i))
        lines.append('line("reduce %d", String(a%d.reduce((acc, x) => acc + x, 0)));' % (i, i))
        lines.append(
            'line("jsonnest %d", JSON.stringify({ k: a%d, t: [%d, "%d"] }, null, %d));'
            % (i, i, nums[0], nums[-1], rng.randint(0, 2))
        )
    return lines


def indexarg_lines(rng, count):
    """A number in an index position, which is ToIntegerOrInfinity first.

    Every one of these was wrong in the runtime in one night: `charAt` and
    `String#at` passed the fraction through to the read and answered undefined,
    and `Array#at` added the length before truncating. A session that only ever
    indexes with whole numbers cannot see any of it.
    """
    lines = []
    words = ["abc", "a", "", "aXbXc", "\u00e9t\u00e9", "a b"]
    for i in range(count // 6):
        word = rng.choice(words)
        index = rng.choice(["1.9", "-1.9", "-0.5", "0.4", "2.5", "NaN", "-2.5", "1"])
        lines.append(
            'line("charat %d", String("%s".charAt(%s)));' % (i, word, index)
        )
        lines.append('line("at %d", String("%s".at(%s)));' % (i, word, index))
        nums = ",".join(str(rng.randint(-9, 9)) for _ in range(rng.randint(1, 4)))
        lines.append('const ia%d = [%s];' % (i, nums))
        lines.append('line("arrat %d", String(ia%d.at(%s)));' % (i, i, index))
        lines.append(
            'line("slice %d", JSON.stringify("%s".slice(%s)));' % (i, word, index)
        )
    return lines


def numberparse_lines(rng, count):
    """Reading a number out of text, which is where a BOM and a no-break space live.

    The whitespace both sets skip was wrong in one night, and a sign in front of a
    hexadecimal literal was accepted where the reference refuses it. Neither is
    reachable from a session that only ever parses clean digits.
    """
    texts = [
        "42", " 42 ", "\uFEFF42", "\u00A042", "\u300042", "\u202842",
        "42\u00A0", "\u00A0", "-0x10", "0x10", "0b101", "0o17", "4.5e2",
        "  7abc", "-", "0.", ".5", "1_0", "Infinity", "-Infinity",
    ]
    lines = []
    for i in range(count // 6):
        text = rng.choice(texts)
        lines.append('line("num %d", String(Number("%s")));' % (i, text))
        lines.append('line("pint %d", String(parseInt("%s", 10)));' % (i, text))
        lines.append('line("pfloat %d", String(parseFloat("%s")));' % (i, text))
        number = rng.choice([0.5, 255.5, 1.5, -2.25, 0.1, 16])
        base = rng.choice([2, 4, 8, 16, 32])
        lines.append('line("radix %d", (%r).toString(%d));' % (i, number, base))
    return lines


def tojson_lines(rng, count):
    """A value that names its own JSON form.

    The hook was asked of class instances only, so a plain object literal -- the
    shape a request body is built from -- had its fields written instead.
    """
    lines = []
    for i in range(count // 6):
        text = rng.choice(["custom", "x", "0"])
        lines.append(
            'const tj%d = { a: %d, toJSON: () => "%s" };'
            % (i, rng.randint(0, 9), text)
        )
        lines.append('line("tojson %d", JSON.stringify(tj%d));' % (i, i))
    return lines


def build(seed, count):
    rng = random.Random(seed)
    body = (
        date_lines(rng, count)
        + number_lines(rng, count)
        + string_lines(rng, count)
        + collection_lines(rng, count)
        + regex_lines(rng, count)
        + arrayjson_lines(rng, count)
        + indexarg_lines(rng, count)
        + numberparse_lines(rng, count)
        + tojson_lines(rng, count)
    )
    return TANDEM_HEADER + "\n".join(body) + "\n", NODE_HEADER + "\n".join(body) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=int, default=None, help="session seed (printed)")
    parser.add_argument("--count", type=int, default=200, help="expressions to generate")
    parser.add_argument("--zone", default="UTC", help="TZ for both sides")
    parser.add_argument("--keep", default=None, help="directory to keep the session in")
    args = parser.parse_args()

    seed = args.seed if args.seed is not None else random.randrange(1 << 30)
    tandem_src, node_src = build(seed, args.count)

    out_dir = args.keep or tempfile.mkdtemp(prefix=f"tandem-session-{seed}-")
    os.makedirs(out_dir, exist_ok=True)
    tdm = os.path.join(out_dir, "session.tdm")
    js = os.path.join(out_dir, "session.js")
    with open(tdm, "w") as f:
        f.write(tandem_src)
    with open(js, "w") as f:
        f.write(node_src)

    tandem_bin = os.path.join(ROOT, "bin", "tandem")
    if not os.path.exists(tandem_bin):
        print(f"differential session: build the compiler first ({tandem_bin})", file=sys.stderr)
        return 2

    env = dict(os.environ, TZ=args.zone)
    try:
        node_out = subprocess.run(["node", js], capture_output=True, text=True, env=env)
    except FileNotFoundError:
        print("differential session: node is missing", file=sys.stderr)
        return 2
    tandem_out = subprocess.run([tandem_bin, "run", tdm], capture_output=True, text=True, env=env)

    with open(os.path.join(out_dir, "node.out"), "w") as f:
        f.write(node_out.stdout)
    with open(os.path.join(out_dir, "tandem.out"), "w") as f:
        f.write(tandem_out.stdout)

    lines = len(node_out.stdout.splitlines())
    print(f"session seed {seed}  zone {args.zone}  {lines} lines  {out_dir}")
    if node_out.returncode != 0 or tandem_out.returncode != 0:
        print("node exit %d, tandem exit %d" % (node_out.returncode, tandem_out.returncode))
        if node_out.stderr:
            print("--- node stderr ---\n" + node_out.stderr.strip())
        if tandem_out.stderr:
            print("--- tandem stderr ---\n" + tandem_out.stderr.strip())
        return 1

    same = node_out.stdout == tandem_out.stdout
    if same:
        print("sides agree on every line")
        return 0
    import difflib

    diff = difflib.unified_diff(
        node_out.stdout.splitlines(),
        tandem_out.stdout.splitlines(),
        fromfile="node",
        tofile="tandem",
        lineterm="",
        n=1,
    )
    print("\n".join(diff))
    return 1


if __name__ == "__main__":
    sys.exit(main())
