// The reference side of 1027-reference-surface-text.tdm: the same forty
// labelled values through node. The runner compares the two stdouts byte for
// byte, so this file and its Tandem twin must stay in step expression for
// expression.
const line = (k, v) => console.log(k + "=" + v);
line("upper-eszett", "Stra\\u00dfe".toUpperCase());
line("nfd-length", String("\\u00e9".normalize("NFD").length));
line("flatmap", [1, 2, 3].flatMap(x => [x, x * 2]).join(","));
line("reduce-noinit", String([1, 2, 3].reduce((acc, x) => acc + x)));
line("json-nan", JSON.stringify(NaN));
line("json-inf", JSON.stringify([Infinity, -Infinity]));
line("json-tab", JSON.stringify({ a: [1, { b: 2 }] }, null, "\\t"));
line("exp-default", (0.000001).toExponential());
line("maxvalue", Number.MAX_VALUE.toString());
line("pow63", Math.pow(2, 63).toFixed(0));
line("padstart-multi", "abc".padStart(5, "12"));
line("repeat-thrice", "x".repeat(3));
line("sort-reverse", [3, 1, 2].sort().reverse().join(","));
line("utc-day", String(new Date(Date.UTC(2020, 0, 1)).getUTCDay()));
line("keys-order", Object.keys({ b: 1, a: 2 }).join(","));
line("entries-flat", Object.entries({ a: 1, b: 2 }).flat().join(","));
line("hypot", String(Math.hypot(3, 4)));
line("cbrt", String(Math.cbrt(27)));
line("imul", String(Math.imul(7, 6)));
line("exp3", (1234.5678).toExponential(3));
line("split-class", "a-b_c".split(/[-_]/).join(","));
line("reorder-date", "2024-02-14".replace(/(\\d+)-(\\d+)-(\\d+)/, "$3/$2/$1"));
line("trim-end", "[" + "  x  ".trimEnd() + "]");
line("flat-infinity", [1, [2, [3, [4]]]].flat(Infinity).join(","));
line("at-neg2", "abcdef".at(-2));
line("slice-neg", "abcdef".slice(-3, -1));
line("from-entries", JSON.stringify(Object.fromEntries([["a", 1], ["b", 2]])));
line("pow-frac", Math.pow(2, 0.5).toString());
line("tofixed-neg", (-1.5).toFixed(0));
line("round-neg", Math.round(-1.5).toString());
line("trunc-neg", Math.trunc(-1.7).toString());
line("sign-negzero", String(Math.sign(-0)));
line("sort-stability", [["b", 1], ["a", 1], ["c", 0]].sort((x, y) => x[1] - y[1]).map(p => p[0]).join(","));
line("join-holes", [1, 2, 3].join());
line("char-at", "abc".charAt(1) + "abc".charCodeAt(1));
line("codepoint-astral", String("\\u{1F600}".codePointAt(0)));
line("concat-mixed", "a".concat("b", "c", "d", "e", "f", "g"));
line("indexof-empty", String("abc".indexOf("")));
line("replace-empty", "abc".replace("", "X"));
line("split-limit3", JSON.stringify("a,b,c,d".split(",", 3)));
