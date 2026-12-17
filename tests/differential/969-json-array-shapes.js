console.log("flat=" + JSON.stringify([1, 2, 3]));
console.log("one=" + JSON.stringify([[1, 2], [3]]));
console.log("deep=" + JSON.stringify([[[1]]]));
console.log("mixed=" + JSON.stringify([1, "two", true, null]));
console.log("empty=" + JSON.stringify([]));
console.log("emptyin=" + JSON.stringify([[], {}]));
console.log("objinarr=" + JSON.stringify([{ a: 1 }, { b: [2] }]));
console.log("strs=" + JSON.stringify(["a", "b c", ""]));
