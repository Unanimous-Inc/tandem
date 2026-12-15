const identity = () => {
  const a = [1, 2];
  return a.fill(9) === a;
};
console.log("range=" + [1, 2, 3, 4].fill(0, 1, 3).join(","));
console.log("negstart=" + [1, 2, 3, 4].fill(9, -2).join(","));
console.log("negend=" + [1, 2, 3, 4].fill(9, 1, -1).join(","));
console.log("pastend=" + [1, 2].fill(0, 5).join(","));
console.log("empty-range=" + [1, 2, 3].fill(0, 2, 1).join(","));
console.log("whole=" + [1, 2, 3].fill(0).join(","));
console.log("empty=" + [].fill(1).length);
console.log("returns-self=" + identity());
