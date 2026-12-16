// The reference reads the string as code points, which is what Tandem's
// strings are: Array.from splits by code point rather than by code unit.
const codes = (s) => [...s].map((c) => c.codePointAt(0)).join(",");
console.log("empty=" + codes(String.fromCharCode()));
console.log("one=" + codes(String.fromCharCode(65)));
console.log("six=" + codes(String.fromCharCode(65, 66, 67, 68, 69, 70)));
console.log("seven=" + codes(String.fromCharCode(72, 101, 108, 108, 111, 44, 33)));
console.log("nine=" + codes(String.fromCharCode(65, 66, 67, 68, 69, 70, 71, 72, 73)));
console.log("surrogate=" + codes(String.fromCharCode(0xD800)));
console.log("highest=" + codes(String.fromCharCode(0xFFFF)));
console.log("cp-empty=" + codes(String.fromCodePoint()));
console.log("cp-emoji=" + codes(String.fromCodePoint(0x1F600)));
console.log("cp-six=" + codes(String.fromCodePoint(65, 66, 67, 68, 69, 70)));
console.log("cp-nine=" + codes(String.fromCodePoint(0x1F600, 0x1F601, 65, 66, 67, 68, 69, 70, 71)));
