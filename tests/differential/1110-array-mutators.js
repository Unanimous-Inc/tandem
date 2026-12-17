const a = [1, 2, 3];
console.log("push=" + a.push(4, 5) + " arr=" + a.join(","));
console.log("pop=" + a.pop() + " arr=" + a.join(","));
console.log("shift=" + a.shift() + " arr=" + a.join(","));
console.log("unshift=" + a.unshift(0, 9) + " arr=" + a.join(","));
const e = [];
console.log("popempty=" + e.pop());
console.log("shiftempty=" + e.shift());
console.log("len=" + e.length);
