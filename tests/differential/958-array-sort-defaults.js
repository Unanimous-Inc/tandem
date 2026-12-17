console.log("lex=" + [10, 9, 1].sort().join(","));
console.log("lex2=" + [3, 20, 100].sort().join(","));
console.log("asc=" + [3, 1, 2].sort((a, b) => a - b).join(","));
console.log("desc=" + [3, 1, 2].sort((a, b) => b - a).join(","));
console.log("len=" + ["bb", "a", "ccc"].sort((a, b) => a.length - b.length).join(","));
console.log("alpha=" + ["b", "a", "c"].sort().join(""));
console.log("case=" + ["B", "a", "C", "b"].sort().join(""));
console.log("single=" + [7].sort().join(","));
const none = [];
console.log("empty=[" + none.sort().join(",") + "]");

const xs = [2, 1];
const ys = xs.sort();
ys.push(3);
console.log("alias=" + xs.join(","));
