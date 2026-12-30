// Programs the playground loads by default. Each one is checked by
// site/scripts/test-playground.mjs, so every example runs and exits 0.

export const examples = [
  {
    id: 'hello',
    name: 'Hello, Tandem',
    source: `// The smallest Tandem program. It runs in a worker on this device;
// nothing is sent to a server.
println("Hello, Tandem — from your browser!");
`,
  },
  {
    id: 'core',
    name: 'Numbers, strings and classes',
    source: `// The language core: numbers, strings, arrays, Map, classes and errors.
println("numbers:", 2 + 3 * 4, 7 / 2, Math.floor(9.8));

const name = "Tandem";
println("strings:", name.length, name.toUpperCase(), name[0]);

const xs: f64[] = [3, 1, 4, 1, 5];
xs.push(9);
println("array:", xs.length, xs[2], xs.join("-"));

const scores = new Map();
scores.set("ada", 36);
scores.set("linus", 28);
println("map:", scores.get("ada"), scores.has("linus"), scores.size);

class Point {
  x: f64 = 0;
  y: f64 = 0;

  constructor(self: Point, x: f64, y: f64) {
    self.x = x;
    self.y = y;
  }

  norm(self: Point): f64 {
    return Math.sqrt(self.x * self.x + self.y * self.y);
  }
}

const p = new Point(3, 4);
println("class:", p.x, p.y, p.norm());

try {
  throw new Error("something failed");
} catch (e) {
  println("caught:", e.message);
}

fn fib(n: f64): f64 { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
println("fib(20):", fib(20));
`,
  },
  {
    id: 'collections',
    name: 'Arrays, closures and control flow',
    source: `// Array methods take Tandem functions, and closures capture their scope.
const nums = [1, 2, 3, 4, 5];
const squares = nums.map((n: f64): f64 => n * n);
const even = squares.filter((n: f64): boolean => n % 2 === 0);
println("squares:", squares.join(", "));
println("even:", even.join(", "));
println("sum:", nums.reduce((a: f64, b: f64): f64 => a + b, 0));

fn makeCounter(start: f64): any {
  let n = start;
  return (): f64 => {
    n++;
    return n;
  };
}

const counter = makeCounter(10);
println("counter:", counter(), counter(), counter());

let total = 0;
for (let i = 1; i <= 10; i++) {
  if (i % 2 === 0) continue;
  total += i;
}
println("odd total:", total);

outer: for (const row of [[1, 2], [3, 4]]) {
  for (const cell of row) {
    if (cell === 3) break outer;
    println("cell", cell);
  }
}
`,
  },
  {
    id: 'classes',
    name: 'Inheritance, getters and errors',
    source: `// Classes, getters/setters, super calls and a typed error subclass.
class Shape {
  static count: f64 = 0;
  label: string = "shape";

  constructor(self: Shape, label: string) {
    self.label = label;
    Shape.count++;
  }

  area(self: Shape): f64 { return 0; }

  get name(self: Shape): string { return "[" + self.label + "]"; }

  set name(self: Shape, v: string) { self.label = v; }

  describe(self: Shape): string {
    return self.name + ": " + Math.round(self.area());
  }
}

class Rect extends Shape {
  w: f64;
  h: f64;

  constructor(self: Rect, w: f64, h: f64) {
    super("rect");
    self.w = w;
    self.h = h;
  }

  area(self: Rect): f64 { return self.w * self.h; }

  describe(self: Rect): string { return super.describe() + "!"; }
}

const r = new Rect(3, 4);
println(r.describe(), "shapes:", Shape.count);
r.name = "box";
println(r.name, r is Shape);

class NotFound extends Error {
  path: string;
  constructor(self: NotFound, path: string) {
    super("no such file: " + path);
    self.path = path;
  }
}

try {
  throw new NotFound("/etc/motd");
} catch (err) {
  if (err is NotFound) println("caught", err.name, err.path);
  println(String(err));
} finally {
  println("always runs");
}
`,
  },
  {
    id: 'toon',
    name: 'TOON encode and decode',
    source: `// TOON (Token-Oriented Object Notation) is built in.
const rows = [
  { sku: "A1", qty: 2, price: 9.99 },
  { sku: "B2", qty: 1, price: 14.5 },
];

const text = TOON.stringify(rows);
println(text);

const back = TOON.parse(text);
println("row 1:", back[1].sku, back[1].qty, back[1].price);
println("json:", JSON.stringify(back));
`,
  },
  {
    id: 'errors',
    name: 'Exit status',
    source: `// An uncaught throw ends the program with exit status 1 and writes the
// message to stderr. Change it to catch the error and the status is 0.
println("about to fail");
throw new Error("boom");
`,
  },
];
