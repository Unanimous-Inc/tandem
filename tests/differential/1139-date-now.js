const first = Date.now();
console.log("after2020=" + (first > 1600000000000));
console.log("before2100=" + (first < 4102444800000));
const second = Date.now();
console.log("monotone=" + (second >= first));
const stamp = Date.now();
console.log("coherent=" + (new Date(stamp).getTime() === stamp));
console.log("isoLength=" + new Date(stamp).toISOString().length);
