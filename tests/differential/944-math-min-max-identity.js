console.log("min-empty=" + String(Math.min()));
console.log("max-empty=" + String(Math.max()));
console.log("min-signed=" + String(1 / Math.min(-0, 0)) + "," + String(1 / Math.min(0, -0)));
console.log("max-signed=" + String(1 / Math.max(-0, 0)) + "," + String(1 / Math.max(0, -0)));
console.log("nan=" + String(Math.min(NaN, 1)) + "," + String(Math.max(1, NaN)));
console.log("one=" + String(Math.min(3)) + "," + String(Math.max(3)));
console.log("zero-only=" + String(1 / Math.max(-0, -0)) + "," + String(1 / Math.min(0, 0)));
