const parts = "a,b,,c".split(",");
console.log("count=" + parts.length);
console.log("joined=" + parts.join("|"));
console.log("roundtrip=" + ("a,b,,c".split(",").join(",") === "a,b,,c"));
console.log("chars=" + "abc".split("").join("-"));
console.log("none=" + "abc".split(",").length);
console.log("edges=" + ",lead".split(",").length + "," + "trail,".split(",").length);
console.log("empty=" + "".split(",").length);
