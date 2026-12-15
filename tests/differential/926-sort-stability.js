const rows = [];
const keys = [2, 1, 2, 1, 3, 1, 2];
for (let i = 0; i < keys.length; i++) rows.push({ k: keys[i], id: "r" + i });
rows.sort((a, b) => a.k - b.k);
console.log("order=" + rows.map((r) => r.id).join(" ").trim());
const nums = [10, 9, 1, 100];
nums.sort((a, b) => a - b);
console.log("numeric=" + nums.join(","));
