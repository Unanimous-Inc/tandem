console.log("int=" + (12345).toExponential(2) + "," + (12345).toExponential(0));
console.log("half=" + (0.5).toExponential(2) + "," + (-0.5).toExponential(1));
console.log("tiny=" + (0.000001).toExponential(3));
console.log("huge=" + (1.7976931348623157e308).toExponential(4));
console.log("zero=" + (0).toExponential(2));

console.log("tie=" + (2.5).toExponential(0) + "," + (0.5).toExponential(0) + "," + (9.99).toExponential(1));
