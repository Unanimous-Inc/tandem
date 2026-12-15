const s = "hello";
console.log("zero=" + s[0]);
console.log("last=" + s[4]);
let neg = s[-1];
console.log("minus1=" + (neg === undefined ? "undefined" : neg));
let neg5 = s[-5];
console.log("minus5=" + (neg5 === undefined ? "undefined" : neg5));
let past = s[9];
console.log("past=" + (past === undefined ? "undefined" : past));
