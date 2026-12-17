console.log("arr=" + [1, 2].concat([3, 4]).join(","));
console.log("val=" + [1].concat(2).join(","));
console.log("str=" + [1].concat("ab").join(","));
console.log("nested=" + [1].concat([[2, 3]]).join(","));
console.log("many=" + [].concat([1], [2], [3]).join(","));
const none = [];
console.log("emptyboth=[" + none.concat([]).join(",") + "]");
console.log("chain=" + [1, 2].concat([3]).concat([4]).join(","));
console.log("spread=" + [...[1, 2], ...[3, 4]].join(","));
console.log("spreadone=" + [...[1, 2], 3].join(","));

const left = [1, 2];
const joined = left.concat([3]);
console.log("left=" + left.join(","));
console.log("joined=" + joined.join(","));
