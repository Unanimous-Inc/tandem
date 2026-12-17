const nums = [1, 2, 3];
console.log(nums.toLocaleString(), nums.join(","), nums.toString());
const holes = [1, null, undefined, 4];
console.log(holes.toLocaleString(), holes.join(","));
console.log([[1, 2], [3]].toLocaleString());
console.log("[" + [].toLocaleString() + "]", "abc".toLocaleString(), "".toLocaleString());
