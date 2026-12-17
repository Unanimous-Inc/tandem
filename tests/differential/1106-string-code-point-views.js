const s = "héllo😀";
console.log("bytes=" + Buffer.byteLength(s));
console.log("cps=" + [...s].map((c) => c.codePointAt(0)).join(","));
console.log("cpat1=" + s.codePointAt(1));
console.log("cpat5=" + s.codePointAt(5));
console.log("asciiBytes=" + Buffer.byteLength("abc"));
console.log("asciiCps=" + [..."abc"].map((c) => c.codePointAt(0)).join(","));
