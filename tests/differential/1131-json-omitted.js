console.log("o=" + JSON.stringify({ a: 1, b: undefined, c: 3 }));
console.log("arr=" + JSON.stringify([1, undefined, 3]));
console.log("one=" + JSON.stringify([undefined]));
console.log("top=" + (JSON.stringify(undefined) === undefined));
console.log("fn=" + JSON.stringify({ a: 1, f: () => 1 }));
