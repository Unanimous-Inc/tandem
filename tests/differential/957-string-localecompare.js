const pairs = [["a", "b"], ["b", "a"], ["a", "a"], ["1", "2"], ["", "a"], ["a", ""], ["a", "ab"], ["ab", "a"]];
for (const [x, y] of pairs) console.log(JSON.stringify([x, y]), Math.sign(x.localeCompare(y)));
const cases = [["a", "B"], ["A", "b"], ["Z", "a"], ["a", "A"], ["A", "a"], ["abc", "ABC"], ["ABC", "abc"]];
for (const [x, y] of cases) console.log(JSON.stringify([x, y]), Math.sign(x.localeCompare(y)));
const accents = [["a", "á"], ["á", "a"], ["ß", "ss"]];
for (const [x, y] of accents) console.log(JSON.stringify([x, y]), Math.sign(x.localeCompare(y)));
