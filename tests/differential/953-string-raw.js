console.log("three=" + String.raw({ raw: ["a", "b", "c"] }, 1, 2));
console.log("one=" + String.raw({ raw: ["only"] }));
console.log("escape=" + String.raw({ raw: ["a\\nb", "\\u0041"] }));
console.log("mixed=" + String.raw({ raw: [1, null, true] }, "first", "second"));
console.log("num=" + String.raw({ raw: ["v="] }, 0.5));
console.log("extra=" + String.raw({ raw: ["a"] }, "x", "y"));
console.log("empty=[" + String.raw({ raw: [] }) + "]");
