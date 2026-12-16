const first = Date.now();
const second = Date.now();
console.log("integer=" + String(first === Math.floor(first)));
console.log("nondecreasing=" + String(second >= first));
console.log("plausible=" + String(first > 1600000000000));
const d = new Date(0);
console.log("epoch=" + String(d.getTime()));
console.log("stamp=" + String(new Date(0).toISOString()));
