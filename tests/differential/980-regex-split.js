console.log("digits=" + "a1b22c".split(/\d+/).join("|"));
console.log("commas=" + "a,b,,c".split(/,/).join("|"));
console.log("none=" + "abc".split(/z/).join("|"));
console.log("limit=" + "a1b2c".split(/\d/, 2).join("|"));
console.log("dash=" + "a-b".split(/-/).join("|"));
console.log("spaces=" + "a  b".split(/\s+/).join("|"));
console.log("leading=" + " a".split(/ /).join("|"));
console.log("whole=" + "abc".split(/abc/).join("|"));
