const fnv = () => 1;
console.log("object=" + JSON.stringify({ a: 1, b: undefined, c: 2 }));
console.log("array=" + JSON.stringify([1, undefined, 2]));
console.log("nested=" + JSON.stringify({ a: 1, f: fnv, c: { d: undefined, e: 3 } }));
console.log("object-in-array=" + JSON.stringify([{ a: undefined }, 1]));
console.log("empty=" + JSON.stringify({ a: undefined, b: undefined }));
console.log("indent=" + JSON.stringify({ a: undefined }, null, 2));
console.log("top-undefined=" + String(JSON.stringify(undefined)));
console.log("top-fn=" + String(JSON.stringify(fnv)));
console.log("fn-in-array=" + JSON.stringify([1, fnv, undefined, 4]));
class Box {
  constructor(x, y) {
    this.x = x;
    this.y = y;
  }
}
console.log("instance=" + JSON.stringify(new Box(1, undefined)));
console.log("kept=" + JSON.stringify({ ok: true }));
