// Tandem samples copied verbatim from SPEC.md (branch spec/model-first-spec) and README.md.
// tests/docs.sh compiles every fence in those files; keep these strings identical.

export const orderClass = "class Order {\n  items: string[] = [];\n  total: f64 = 0;\n\n  add(self: Order, name: string, price: f64): void {\n    self.items.push(name);\n    self.total += price;\n  }\n\n  get count(self: Order): f64 { return self.items.length; }\n}\n\nconst order = new Order();\norder.add(\"book\", 30);\norder.add(\"lamp\", 62);\nprintln(order.count + \" items, total \" + order.total);   // 2 items, total 92\n";

export const rectClass = "interface Named { name(): string; id?: f64; }   // method contract + optional field\n\nabstract class Shape implements Named {\n  static count: f64 = 0;                        // static field\n  nameText: string = \"shape\";\n  constructor(self: Shape, n: string) { self.nameText = n; Shape.count++; }\n  abstract area(self: Shape): f64;              // no body; subclasses must implement\n  name(self: Shape): string { return self.nameText; }\n  get label(self: Shape): string { return \"[\" + self.nameText + \"]\"; }\n  set label(self: Shape, v: string) { self.nameText = v; }\n  describe(self: Shape): string { return self.name() + \": \" + self.area(); }\n  static make(): Shape { return new Rect(1, 1); }\n}\n\nclass Rect extends Shape {\n  w: f64;\n  h: f64;\n  constructor(self: Rect, w: f64, h: f64) {\n    super(\"rect\");                              // must be the first statement\n    self.w = w;\n    self.h = h;\n  }\n  area(self: Rect): f64 { return self.w * self.h; }\n  describe(self: Rect): string { return super.describe() + \"!\"; }\n}\n\nconst r = new Rect(2, 3);\nconst named: Named = r;\nprintln(r.label, r.describe(), named.name(), r is Shape, Shape.count);\n";

export const numericWidths = "let a: i8 = 127;\nlet b: i64 = a + 1;            // i8 + i64 -> i64, 128\nlet half: f64 = 7 / 2;         // 3.5\nlet letter: char = \"é\";\nlet small: u8 = 255;\nlet wide: i64 = small + 100;   // u8 + i64 -> i64, 355 (arithmetic does not wrap)\nlet ratio: f64 = wide + 0.5;   // i64 + f64 -> f64\nprintln(b, half, letter, wide, ratio);\n";

export const numericChecked = "let n: u8 = 255;\nlet x: i64 = 9007199254740992;\nlet pair: u8 = 3;\nlet sum: i64 = pair + 4;\n";

export const strings = "const s = \"héllo\";\nprintln(s.length, s.byteLength(), s.toUpperCase());   // 5 6 HÉLLO\nprintln(s.codePointAt(1), s.at(-1), s.slice(0, 2));\nprintln(`hi ${s}`.length, \"abc\".padStart(5, \".\"));\n";

export const builder = "const b = new Builder();\nb.append(\"ab\").append(\"cd\");\nprintln(b.len(), b.toString());\nconst text = b.take();\nprintln(text, b.len());\n";

export const arrays = "const xs = [3, 1, 2];\nxs.push(4);\nxs.unshift(0);\nprintln(xs.length, xs.at(-1), xs.slice(1, 3).join(\",\"));\nprintln(xs.map((n: f64): f64 => n * 2).filter((n: f64): boolean => n > 2).join(\",\"));\nprintln(xs.toSorted().join(\",\"), xs.toSorted().includes(2));\n";

export const mapSet = "const m = new Map<string, f64>();\nm.set(\"a\", 1);\nm.set(\"b\", 2);\nfor (const [k, v] of m) { println(k, v); }\nconst set = new Set([1, 2, 2]);\nset.add(3);\nprintln(m.get(\"a\"), m.size, set.size, set.has(2), [...set.union(new Set([4]))].join(\",\"));\n";

export const generics = "fn id<T>(x: T): T { return x; }\nclass Box<T> {\n  value: T;\n  constructor(self: Box<T>, v: T) { self.value = v; }\n  get(self: Box<T>): T { return self.value; }\n  map<U>(self: Box<T>, f: (v: T) => U): Box<U> { return new Box<U>(f(self.value)); }\n}\ninterface Pair<A, B> { first: A; second: B; }\nconst b: Box<f64> = new Box<f64>(1);\nconst c = new Box(\"hi\");\nprintln(id<f64>(3), b.map((n: f64): string => String(n)).get(), c.get());\n";

export const generator = "fn* counter(limit: f64) {                // generator\n  let i = 0;\n  while (i < limit) { yield i; i++; }\n}\nfn* twice(): any { yield* counter(2); }  // delegate\nconst c = counter(3);\nprintln(c.next(), c.send(\"ignored\"), c.done);\nfor (const v of twice()) { println(v); }\nprintln([...counter(2)].length);\n";

export const asyncValue = "async fn value(id: f64): string { await delay(1); return \"v\" + id; }\nconst both = await Promise.all([value(1), value(2)]);\nconst settled = await Promise.allSettled([value(3)]);\nconst first = await Promise.race([value(4)]);\nconst ok = await Promise.any([value(5)]);\nconst { promise, resolve, reject } = Promise.withResolvers();\nresolve(1);\nprintln(await promise, both.length, settled.length, first, ok);\nasync fn* ticker(n: f64) { for (let i = 0; i < n; i++) { yield i; } }\nfor await (const v of ticker(2)) { println(v); }\n";

export const deferBuffer = "fn withBuffer(): f64 {\n  const buf = memory.alloc(8);\n  defer memory.free(buf);          // runs on return, throw or normal exit\n  memory.write(buf, 0, 65);\n  return memory.read(buf, 0);\n}\nprintln(withBuffer());\n";

export const memoryBuffer = "const buf = memory.alloc(64);\nmemory.writeString(buf, 0, \"hello\");\nprintln(memory.readString(buf, 0, 5), memory.size(buf));   // hello 64\nmemory.free(buf);\n";

export const moduleLib = "// library file\nexport const PI: f64 = 3.14159;\nexport fn area(r: f64): f64 { return PI * r * r; }\nexport class Vec { x: f64 = 0; }\nexport let made = 0;\nexport type Id = f64;\nexport default fn version(): string { return \"1.0\"; }\n";

export const moduleImport = "import version from \"./lib/geometry.tdm\";       // default export\nimport { area, Vec } from \"./lib/geometry.tdm\"; // named exports\nimport { area as circleArea } from \"./lib/geometry.tdm\";\nimport * as geo from \"./lib/geometry.tdm\";      // namespace object\nimport \"./lib/geometry.tdm\";                    // side effects only\nexport { Vec };                                 // re-export an import\nexport { area } from \"./lib/geometry.tdm\";\nexport * from \"./lib/geometry.tdm\";             // every named export except default\nexport * as geo2 from \"./lib/geometry.tdm\";\nconst mod = await import(\"./lib/geometry.tdm\"); // dynamic: a promise of the namespace\n";
