const parts = "a,b,,c".split(",");
console.log("count=" + parts.length);
console.log("joined=" + parts.join("|"));
console.log("roundtrip=" + ("a,b,,c".split(",").join(",") === "a,b,,c"));
console.log("chars=" + "abc".split("").join("-"));
console.log("none=" + "abc".split(",").length);
console.log("edges=" + ",lead".split(",").length + "," + "trail,".split(",").length);
console.log("empty=" + "".split(",").length);

// Nullish elements, the delimiters they sit between, and one level of nesting.
const nil = null;
const gone = undefined;
console.log("mixed=[" + [1, [2, 3], nil, gone].join(",") + "]");
console.log("str-null=[" + String([nil]) + "]");
console.log("empty-array=[" + [].join() + "]");
console.log("one-null=[" + [nil].join("-") + "]");
console.log("two-null=[" + [nil, nil].join("-") + "]");
console.log("nested=[" + [[1, 2], [3]].join(";") + "]");
console.log("str-nested=[" + String([[1, 2], [3]]) + "]");
console.log("deep=[" + [[nil]].join(";") + "]");
console.log("gaps=[" + [nil, "a", gone, 1].join("|") + "]");
console.log("nested-gaps=[" + [["a", nil], [nil, "b"]].join(";") + "]");
console.log("null-string=" + String(nil));
console.log("null-concat=" + ("x" + nil));
console.log("undefined-string=" + String(gone));
