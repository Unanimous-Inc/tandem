const a = [5, 12, 8];
console.log("find=" + a.find((x) => x > 10));
console.log("findIndex=" + a.findIndex((x) => x > 10));
console.log("findLast=" + a.findLast((x) => x > 4));
console.log("findLastIndex=" + a.findLastIndex((x) => x > 4));
console.log("idxArg=" + [10, 20].findIndex((x, i) => i === 1));
console.log("none=" + (a.find((x) => x > 99) === undefined));
console.log("noneIdx=" + a.findIndex((x) => x > 99));
console.log("noneLastIdx=" + a.findLastIndex((x) => x > 99));
