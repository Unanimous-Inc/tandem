const a = [3, 1, 2];
console.log(JSON.stringify(a.toReversed()), JSON.stringify(a));
console.log(JSON.stringify(a.toSorted()), JSON.stringify(a.toSorted((x, y) => y - x)));
console.log(JSON.stringify(a.toSpliced(1, 1)), JSON.stringify(a.toSpliced(1, 0, 9, 8)), JSON.stringify(a.toSpliced(-1, 5)));
console.log(JSON.stringify(a));
console.log(JSON.stringify(["b", "a", "c"].toSorted()), JSON.stringify([10, 9, 1].toSorted()));
console.log(JSON.stringify([].toReversed()), JSON.stringify([1].toSpliced(0, 0, 2)));
