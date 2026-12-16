console.log("five=" + (5).toPrecision(2) + "," + (5).toPrecision(1) + "," + (5).toPrecision(4));
console.log("zero=" + (0).toPrecision(2) + "," + (0).toPrecision(1));
console.log("wide=" + (12345).toPrecision(3) + "," + (12345).toPrecision(6));
console.log("small=" + (0.000012345).toPrecision(2) + "," + (0.00012345).toPrecision(2));
console.log("negative=" + (-12345).toPrecision(3) + "," + (-0.5).toPrecision(1));
console.log("max=" + (1.7976931348623157e308).toPrecision(4));
console.log("tiny=" + (5e-324).toPrecision(3));
console.log("plain=" + (3.14159).toPrecision(3) + "," + (100).toPrecision(2));

console.log("tie=" + (2.5).toPrecision(1) + "," + (3.5).toPrecision(1) + "," + (-2.5).toPrecision(1));
