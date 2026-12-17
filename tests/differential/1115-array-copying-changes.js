const a = [3, 1, 2];
console.log("sorted=" + a.toSorted().join(",") + " a=" + a.join(","));
console.log("sortedDesc=" + [3, 1, 2].toSorted((x, y) => y - x).join(","));
console.log("reversed=" + [1, 2, 3].toReversed().join(","));
const b = [1, 2, 3];
console.log("reversed2=" + b.toReversed().join(",") + " b=" + b.join(","));
console.log("spliced=" + [1, 2, 3].toSpliced(1, 1, 9).join(","));
console.log("with=" + [1, 2, 3].with(1, 9).join(","));
console.log("withNeg=" + [1, 2, 3].with(-1, 9).join(","));
