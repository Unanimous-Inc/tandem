console.log("rr1=" + [1, 2, 3].reduceRight((acc, x) => acc - x));
console.log("rr2=" + [1, 2, 3].reduceRight((acc, x) => acc - x, 10));
console.log("rr3=" + ["a", "b", "c"].reduceRight((acc, x) => acc + x));
console.log("rr4=" + [].reduceRight((acc, x) => acc + x, "s"));
