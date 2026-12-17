console.log("obj=" + JSON.stringify({ a: 1 }, null, 2));
console.log("arr=" + JSON.stringify([1], null, 2));
console.log("nest=" + JSON.stringify({ a: { b: 2 } }, null, 2));
console.log("compact=" + JSON.stringify({ a: 1 }));
