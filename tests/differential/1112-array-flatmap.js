console.log("fm1=" + [1, 2, 3].flatMap((x) => [x, x * 2]).join(","));
console.log("fm2=" + [1, 2].flatMap((x) => x * 2).join(","));
console.log("fm3=" + [[1, 2], [3]].flatMap((x) => x).join(","));
console.log("fm4=" + [1, 2].flatMap((x) => []).length);
