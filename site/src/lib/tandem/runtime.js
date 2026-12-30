// The Tandem interpreter that runs a visitor's program inside a Web Worker.
// It covers the language core the playground exposes: numbers, strings,
// arrays, objects, Map/Set, classes, closures, control flow, errors, JSON,
// Math and TOON. Anything outside that subset (imports, async, generators,
// processes, files, sockets) raises a plain message saying so.

import { parse } from './parser.js';
import { TandemSyntaxError } from './lexer.js';
import { toonStringify, toonParse } from './toon.js';

export class ThrowSignal {
  constructor(value) {
    this.value = value;
  }
}
class ReturnSignal {
  constructor(value) {
    this.value = value;
  }
}
class BreakSignal {
  constructor(label) {
    this.label = label;
  }
}
class ContinueSignal {
  constructor(label) {
    this.label = label;
  }
}

export class TandemRuntimeError extends Error {
  constructor(message) {
    super(message);
    this.name = 'RuntimeError';
  }
}

export class TObject {
  constructor(cls = null) {
    this.cls = cls;
    this.props = new Map();
  }
}

export class TMap {
  constructor(entries = []) {
    this.data = new Map();
    for (const pair of entries) {
      if (Array.isArray(pair) && pair.length >= 2) this.data.set(pair[0], pair[1]);
      else if (pair instanceof TSet) this.data.set(pair.data.values().next().value, undefined);
    }
  }
}

export class TSet {
  constructor(values = []) {
    this.data = new Set();
    for (const v of values) this.data.add(v);
  }
}

export class TFunction {
  constructor(fields) {
    Object.assign(this, { kind: 'function' }, fields);
  }
}

export class TBuiltin {
  constructor(name, fn, boundSelf) {
    this.kind = 'builtin';
    this.name = name;
    this.fn = fn;
    this.boundSelf = boundSelf;
  }
}

export class TClass {
  constructor(name, parent, closure) {
    this.kind = 'class';
    this.name = name;
    this.parent = parent;
    this.fields = [];
    this.methods = new Map();
    this.statics = new Map();
    this.constructorDef = null;
    this.closure = closure;
  }
}

export class TBuiltinClass {
  constructor(name, construct, staticProps = {}, parent = null) {
    this.kind = 'builtin-class';
    this.name = name;
    this.construct = construct;
    this.staticProps = staticProps;
    this.parent = parent;
  }
}

export class TNamespace {
  constructor(name, members = {}) {
    this.kind = 'namespace';
    this.name = name;
    this.members = members instanceof Map ? members : new Map(Object.entries(members));
  }
}

export class TRegex {
  constructor(pattern, flags) {
    try {
      this.re = new RegExp(pattern, flags);
    } catch (err) {
      throw new TandemRuntimeError(`invalid regular expression: ${err.message}`);
    }
    this.pattern = pattern;
    this.flags = flags;
  }
}

export class TEnumValue {
  constructor(value, name, enumName) {
    this.kind = 'enum';
    this.value = value;
    this.name = name;
    this.enumName = enumName;
  }
}

export class TSuper {
  constructor(parent, self) {
    this.kind = 'super';
    this.parent = parent;
    this.self = self;
  }
}

export class TDate {
  constructor(ms = Date.now()) {
    this.time = ms;
  }
}

class Env {
  constructor(parent = null) {
    this.vars = new Map();
    this.parent = parent;
  }
  define(name, value, isConst = false) {
    this.vars.set(name, { value, isConst });
  }
  hasOwn(name) {
    return this.vars.has(name);
  }
  lookup(name) {
    for (let env = this; env; env = env.parent) {
      if (env.vars.has(name)) return env;
    }
    return null;
  }
  get(name) {
    const env = this.lookup(name);
    return env ? env.vars.get(name).value : undefined;
  }
  set(name, value, ctx) {
    const env = this.lookup(name);
    if (!env) return false;
    const slot = env.vars.get(name);
    if (slot.isConst) throw new TandemRuntimeError(`cannot assign to const '${name}'`);
    slot.value = value;
    return true;
  }
}

export function isTruthy(v) {
  if (v === null || v === undefined || v === false) return false;
  if (v === true) return true;
  if (typeof v === 'number') return v !== 0 && !Number.isNaN(v);
  if (typeof v === 'string') return v.length > 0;
  return true;
}

export function kindOf(v) {
  if (v instanceof TEnumValue) return 'number';
  if (v === null) return 'object';
  if (v === undefined) return 'undefined';
  if (typeof v === 'number') return 'number';
  if (typeof v === 'string') return 'string';
  if (typeof v === 'boolean') return 'boolean';
  if (v instanceof TFunction || v instanceof TBuiltin) return 'function';
  if (v instanceof TClass || v instanceof TBuiltinClass) return 'function';
  return 'object';
}

export function isErrorValue(v) {
  if (!(v instanceof TObject)) return false;
  if (v.cls && v.cls.isErrorClass) return true;
  return false;
}

export class Interpreter {
  constructor(options = {}) {
    this.stdout = '';
    this.stderr = '';
    this.steps = options.maxSteps ?? 8_000_000;
    this.globals = new Env(null);
    this.installGlobals();
  }

  write(text, stream = 'stdout') {
    if (stream === 'stderr') this.stderr += text;
    else this.stdout += text;
    if (this.onOutput) this.onOutput(text, stream);
  }

  step() {
    if (--this.steps < 0) throw new TandemRuntimeError('execution limit reached (possible infinite loop)');
  }

  run(source) {
    let ast;
    try {
      ast = parse(source);
    } catch (err) {
      if (err instanceof TandemSyntaxError) {
        this.stderr += `SyntaxError: ${err.message}\n`;
        return { stdout: this.stdout, stderr: this.stderr, exitCode: 1 };
      }
      throw err;
    }
    const ctx = {
      interp: this,
      selfStack: [],
      superStack: [],
      classStack: [],
    };
    try {
      this.execBlock(ast.body, this.globals, ctx, false, null);
      return { stdout: this.stdout, stderr: this.stderr, exitCode: 0 };
    } catch (err) {
      if (err instanceof ThrowSignal) {
        this.stderr += `${this.describeThrown(err.value)}\n`;
        return { stdout: this.stdout, stderr: this.stderr, exitCode: 1 };
      }
      if (err instanceof TandemRuntimeError || err instanceof TandemSyntaxError) {
        this.stderr += `${err.name === 'SyntaxError' ? 'SyntaxError' : 'RuntimeError'}: ${err.message}\n`;
        return { stdout: this.stdout, stderr: this.stderr, exitCode: 1 };
      }
      if (err instanceof RangeError && /call stack/.test(err.message)) {
        this.stderr += 'RuntimeError: maximum call stack size exceeded\n';
        return { stdout: this.stdout, stderr: this.stderr, exitCode: 1 };
      }
      this.stderr += `RuntimeError: ${err?.message || String(err)}\n`;
      return { stdout: this.stdout, stderr: this.stderr, exitCode: 1 };
    }
  }

  describeThrown(v) {
    if (isErrorValue(v)) {
      const name = this.getOwnProp(v, 'name');
      const message = this.getOwnProp(v, 'message');
      if (typeof name === 'string' && typeof message === 'string') return `${name}: ${message}`;
      if (typeof message === 'string') return message;
    }
    if (v instanceof TObject && (v.props.has('name') || v.props.has('message'))) {
      const name = v.props.get('name');
      const message = v.props.get('message');
      const nm = typeof name === 'string' ? name : 'Error';
      const msg = message === undefined ? '' : this.toStr(message);
      return msg ? `${nm}: ${msg}` : nm;
    }
    return this.toStr(v);
  }

  getOwnProp(obj, name) {
    if (obj instanceof TObject) return obj.props.get(name);
    return undefined;
  }

  // ---- value conversion -------------------------------------------------

  toStr(v, seen = new Set()) {
    if (v === undefined) return 'undefined';
    if (v === null) return 'null';
    if (v instanceof TEnumValue) return v.name;
    if (typeof v === 'boolean') return v ? 'true' : 'false';
    if (typeof v === 'number') return formatNumber(v);
    if (typeof v === 'string') return v;
    if (Array.isArray(v)) {
      return v.map((item) => (item === null || item === undefined ? '' : this.toStr(item, seen))).join(',');
    }
    if (v instanceof TObject) {
      if (isErrorValue(v) || v.props.has('name') && v.props.has('message') && v.props.get('name') && v.cls?.isErrorClass) {
        const name = v.props.get('name') ?? 'Error';
        const message = v.props.get('message') ?? '';
        return message === '' ? String(name) : `${name}: ${message}`;
      }
      const toStringSlot = this.findClassMember(v.cls, 'toString');
      if (toStringSlot && toStringSlot.fn) {
        if (seen.has(v)) return '[Circular]';
        seen.add(v);
        const result = this.callUserFunction(toStringSlot.fn, [v], {}, { interp: this, selfStack: [], superStack: [] }, v);
        return typeof result === 'string' ? result : this.toStr(result, seen);
      }
      return this.inspect(v, new Set());
    }
    if (v instanceof TMap || v instanceof TSet) return this.inspect(v, new Set());
    if (v instanceof TClass || v instanceof TBuiltinClass) return `[class ${v.name}]`;
    if (v instanceof TFunction || v instanceof TBuiltin) return `[Function: ${v.name || 'anonymous'}]`;
    if (v instanceof TRegex) return `/${v.pattern}/${v.flags}`;
    if (v instanceof TDate) return new Date(v.time).toISOString();
    if (v instanceof TNamespace) return `[object ${v.name}]`;
    return String(v);
  }

  inspect(v, seen = new Set()) {
    if (v === undefined) return 'undefined';
    if (v === null) return 'null';
    if (v instanceof TEnumValue) return String(v.value);
    if (typeof v === 'number') return formatNumber(v);
    if (typeof v === 'boolean') return v ? 'true' : 'false';
    if (typeof v === 'string') return `'${v.replace(/\\/g, '\\\\').replace(/'/g, "\\'").replace(/\n/g, '\\n')}'`;
    if (Array.isArray(v)) {
      if (seen.has(v)) return '[Circular]';
      seen.add(v);
      const items = v.map((item) => this.inspect(item, seen));
      seen.delete(v);
      return items.length ? `[ ${items.join(', ')} ]` : '[]';
    }
    if (v instanceof TObject) {
      if (seen.has(v)) return '[Circular]';
      seen.add(v);
      const parts = [];
      for (const [k, val] of v.props) parts.push(`${k}: ${this.inspect(val, seen)}`);
      seen.delete(v);
      const body = parts.length ? `{ ${parts.join(', ')} }` : '{}';
      if (v.cls && !v.cls.isErrorClass) return `${v.cls.name} ${body}`;
      if (v.cls && v.cls.isErrorClass) return `${v.cls.name || 'Error'} ${body}`;
      return body;
    }
    if (v instanceof TMap) return 'Map { __data: object }';
    if (v instanceof TSet) return 'Set { __data: object }';
    if (v instanceof TFunction) return `[Function: ${v.name || 'anonymous'}]`;
    if (v instanceof TBuiltin) return `[Function: ${v.name || 'anonymous'}]`;
    if (v instanceof TRegex) return `/${v.pattern}/${v.flags}`;
    return String(v);
  }

  // ---- scope helpers ----------------------------------------------------

  lookup(env, name, ctx) {
    const found = env.lookup(name);
    if (found) return found.vars.get(name).value;
    if (this.globals.vars.has(name)) return this.globals.vars.get(name).value;
    if (name === 'undefined') return undefined;
    throw new TandemRuntimeError(`${name} is not defined`);
  }

  assign(env, name, value) {
    const found = env.lookup(name);
    if (!found) {
      if (this.globals.vars.has(name)) {
        const slot = this.globals.vars.get(name);
        if (slot.isConst) throw new TandemRuntimeError(`cannot assign to const '${name}'`);
        slot.value = value;
        return;
      }
      throw new TandemRuntimeError(`${name} is not defined`);
    }
    const slot = found.vars.get(name);
    if (slot.isConst) throw new TandemRuntimeError(`cannot assign to const '${name}'`);
    slot.value = value;
  }

  bindPattern(pattern, value, env, ctx, isConst = false) {
    if (!pattern) return;
    if (pattern.type === 'IdentPattern') {
      if (pattern.name === '_') return;
      env.define(pattern.name, value, isConst);
      return;
    }
    if (pattern.type === 'ArrayPattern') {
      const items = this.toIterable(value, ctx);
      let index = 0;
      for (const el of pattern.elements) {
        if (el === null) {
          index++;
          continue;
        }
        if (el.rest) {
          this.bindPattern(el.target, items.slice(index), env, ctx, isConst);
          index = items.length;
          continue;
        }
        let item = items[index++];
        if (item === undefined && el.def) item = this.evalExpr(el.def, env, ctx);
        this.bindPattern(el.target, item, env, ctx, isConst);
      }
      return;
    }
    if (pattern.type === 'ObjectPattern') {
      const used = new Set();
      for (const prop of pattern.props) {
        if (prop.rest) {
          const restObj = new TObject();
          if (value instanceof TObject) {
            for (const [k, v] of value.props) if (!used.has(k)) restObj.props.set(k, v);
          }
          this.bindPattern(prop.target, restObj, env, ctx, isConst);
          continue;
        }
        const key = prop.computed ? this.toStr(this.evalExpr(prop.key, env, ctx)) : String(prop.key.value);
        used.add(key);
        let item = this.getMember(value, key, ctx);
        if (item === undefined && prop.def) item = this.evalExpr(prop.def, env, ctx);
        this.bindPattern(prop.target, item, env, ctx, isConst);
      }
    }
  }

  // ---- statements -------------------------------------------------------

  execBlock(stmts, env, ctx, createScope = true, label = null) {
    const scope = createScope ? new Env(env) : env;
    // Hoist function declarations.
    for (const stmt of stmts) {
      if (stmt.type === 'FnDecl' && stmt.name) {
        const fn = new TFunction({
          name: stmt.name,
          params: stmt.params,
          body: stmt.body,
          closure: scope,
          isArrow: false,
          isAsync: stmt.isAsync,
          isGenerator: stmt.isGenerator,
        });
        scope.define(stmt.name, fn, false);
      } else if (stmt.type === 'FnDecl' && !stmt.name) {
        // anonymous top-level fn: ignore
      }
    }
    const defers = [];
    try {
      for (const stmt of stmts) {
        this.execStmt(stmt, scope, ctx, defers);
      }
    } finally {
      for (let i = defers.length - 1; i >= 0; i--) {
        try {
          this.execBlock(defers[i].body, scope, ctx, true);
        } catch (err) {
          if (err instanceof ReturnSignal || err instanceof ThrowSignal) {
            // A defer that exits overrides the exit, as Tandem specifies.
            throw err;
          }
          throw err;
        }
      }
    }
    return undefined;
  }

  execStmt(stmt, env, ctx, defers = null) {
    this.step();
    switch (stmt.type) {
      case 'Empty':
        return;
      case 'Import':
        throw new TandemRuntimeError('module imports are not available in the browser playground');
      case 'VarDecl': {
        for (const decl of stmt.decls) {
          let value = undefined;
          if (decl.init) value = this.evalExpr(decl.init, env, ctx);
          this.bindPattern(decl.pattern, value, env, ctx, stmt.kind === 'const');
        }
        return;
      }
      case 'FnDecl':
        return;
      case 'ClassDecl': {
        const cls = this.buildClass(stmt, env, ctx);
        env.define(stmt.name, cls, false);
        return;
      }
      case 'EnumDecl': {
        const ns = new TNamespace(stmt.name);
        for (const m of stmt.members) {
          const wrapped = new TEnumValue(m.value, m.name, stmt.name);
          ns.members.set(m.name, wrapped);
          ns.members.set(String(m.value), m.name);
        }
        env.define(stmt.name, ns, false);
        return;
      }
      case 'ExprStmt':
        this.evalExpr(stmt.expr, env, ctx);
        return;
      case 'Block':
        this.execBlock(stmt.body, env, ctx, true);
        return;
      case 'If':
        if (isTruthy(this.evalExpr(stmt.test, env, ctx))) this.execStmt(stmt.consequent, env, ctx, defers);
        else if (stmt.alternate) this.execStmt(stmt.alternate, env, ctx, defers);
        return;
      case 'While': {
        const label = stmt.__label ?? null;
        while (isTruthy(this.evalExpr(stmt.test, env, ctx))) {
          this.step();
          try {
            this.execStmt(stmt.body, env, ctx, defers);
          } catch (err) {
            if (err instanceof BreakSignal && (err.label === null || err.label === undefined || err.label === label)) break;
            if (err instanceof ContinueSignal && (err.label === null || err.label === undefined || err.label === label)) continue;
            throw err;
          }
        }
        return;
      }
      case 'DoWhile': {
        const label = stmt.__label ?? null;
        for (;;) {
          this.step();
          try {
            this.execStmt(stmt.body, env, ctx, defers);
          } catch (err) {
            if (err instanceof BreakSignal && (err.label === null || err.label === undefined || err.label === label)) break;
            if (err instanceof ContinueSignal && (err.label === null || err.label === undefined || err.label === label)) { /* fallthrough to test */ } else if (err instanceof ContinueSignal) throw err;
          }
          if (!isTruthy(this.evalExpr(stmt.test, env, ctx))) break;
        }
        return;
      }
      case 'For': {
        const label = stmt.__label ?? null;
        const loopEnv = new Env(env);
        if (stmt.init) {
          if (stmt.init.type === 'VarDecl') this.execStmt(stmt.init, loopEnv, ctx);
          else this.evalExpr(stmt.init, loopEnv, ctx);
        }
        for (;;) {
          this.step();
          if (stmt.test && !isTruthy(this.evalExpr(stmt.test, loopEnv, ctx))) break;
          try {
            this.execStmt(stmt.body, loopEnv, ctx, defers);
          } catch (err) {
            if (err instanceof BreakSignal && (err.label === null || err.label === undefined || err.label === label)) break;
            if (err instanceof ContinueSignal && (err.label === null || err.label === undefined || err.label === label)) {
              // fall to update
            } else throw err;
          }
          if (stmt.update) this.evalExpr(stmt.update, loopEnv, ctx);
        }
        return;
      }
      case 'ForOf': {
        const label = stmt.__label ?? null;
        const iterable = this.evalExpr(stmt.iterable, env, ctx);
        let items;
        if (stmt.mode === 'in') {
          items = this.ownKeys(iterable);
        } else {
          items = this.toIterable(iterable, ctx);
        }
        for (const item of items) {
          this.step();
          const loopEnv = new Env(env);
          this.bindPattern(stmt.pattern, item, loopEnv, ctx, stmt.declKind === 'const');
          try {
            this.execStmt(stmt.body, loopEnv, ctx, defers);
          } catch (err) {
            if (err instanceof BreakSignal && (err.label === null || err.label === undefined || err.label === label)) break;
            if (err instanceof ContinueSignal && (err.label === null || err.label === undefined || err.label === label)) continue;
            throw err;
          }
        }
        return;
      }
      case 'Switch': {
        const disc = this.evalExpr(stmt.discriminant, env, ctx);
        let matched = false;
        try {
          for (const c of stmt.cases) {
            if (!matched) {
              if (c.test === null) {
                // default is taken only when nothing matched; handled after loop
                continue;
              }
              if (this.strictEquals(disc, this.evalExpr(c.test, env, ctx))) matched = true;
            }
            if (matched) {
              for (const s of c.consequent) this.execStmt(s, env, ctx, defers);
            }
          }
          if (!matched) {
            const def = stmt.cases.find((c) => c.test === null);
            if (def) for (const s of def.consequent) this.execStmt(s, env, ctx, defers);
          }
        } catch (err) {
          if (err instanceof BreakSignal && (err.label === null || err.label === undefined)) return;
          throw err;
        }
        return;
      }
      case 'Labeled': {
        const body = stmt.body;
        if (['While', 'DoWhile', 'For', 'ForOf'].includes(body.type)) {
          body.__label = stmt.label;
          this.execStmt(body, env, ctx, defers);
          return;
        }
        try {
          this.execStmt(body, env, ctx, defers);
        } catch (err) {
          if (err instanceof BreakSignal && err.label === stmt.label) return;
          throw err;
        }
        return;
      }
      case 'Break':
        throw new BreakSignal(stmt.label);
      case 'Continue':
        throw new ContinueSignal(stmt.label);
      case 'Return':
        throw new ReturnSignal(stmt.arg ? this.evalExpr(stmt.arg, env, ctx) : undefined);
      case 'Throw':
        throw new ThrowSignal(this.evalExpr(stmt.arg, env, ctx));
      case 'Try': {
        let pending = null;
        let error = null;
        try {
          this.execBlock(stmt.block.body, env, ctx, true);
        } catch (err) {
          if (err instanceof ThrowSignal) {
            if (stmt.handler) {
              const catchEnv = new Env(env);
              if (stmt.handler.param) this.bindPattern(stmt.handler.param, err.value, catchEnv, ctx, false);
              try {
                this.execBlock(stmt.handler.body.body, catchEnv, ctx, false);
              } catch (e2) {
                pending = e2;
              }
            } else {
              pending = err;
            }
          } else if (err instanceof ReturnSignal || err instanceof BreakSignal || err instanceof ContinueSignal) {
            pending = err;
          } else {
            error = err;
          }
        } finally {
          // `finally` runs on every exit.
        }
        if (error) throw error;
        if (stmt.finalizer) {
          try {
            this.execBlock(stmt.finalizer.body, env, ctx, true);
          } catch (err) {
            throw err;
          }
        }
        if (pending) throw pending;
        return;
      }
      case 'Defer':
        if (defers) defers.push(stmt);
        return;
      default:
        throw new TandemRuntimeError(`unsupported statement '${stmt.type}'`);
    }
  }

  ownKeys(value) {
    if (value instanceof TObject) {
      const keys = [...value.props.keys()].filter((k) => !k.startsWith('__'));
      return keys;
    }
    if (Array.isArray(value)) return value.map((_, i) => String(i));
    if (typeof value === 'string') return [...value].map((_, i) => String(i));
    if (value instanceof TMap) return [...value.data.keys()].map((k) => this.toStr(k));
    if (value instanceof TNamespace) return [...value.members.keys()];
    return [];
  }

  toIterable(value, ctx) {
    if (Array.isArray(value)) return value;
    if (typeof value === 'string') return [...value];
    if (value instanceof TSet) return [...value.data];
    if (value instanceof TMap) return [...value.data.entries()].map(([k, v]) => [k, v]);
    if (value instanceof TObject) {
      const iter = this.findClassMember(value.cls, 'iterate');
      if (iter && iter.fn) {
        const inner = this.callUserFunction(iter.fn, [value], {}, ctx, value);
        return this.toIterable(inner, ctx);
      }
    }
    if (value instanceof TBuiltinClass) return [];
    throw new TandemRuntimeError(`${this.toStr(value)} is not iterable`);
  }

  strictEquals(a, b) {
    if (a instanceof TEnumValue) a = a.value;
    if (b instanceof TEnumValue) b = b.value;
    if (a === b) return true;
    if (typeof a === 'number' && typeof b === 'number' && Number.isNaN(a) && Number.isNaN(b)) return false; // === semantics
    return false;
  }

  // ---- classes ----------------------------------------------------------

  buildClass(stmt, env, ctx) {
    let parent = null;
    if (stmt.superClass) {
      parent = this.evalExpr(stmt.superClass, env, ctx);
      if (!(parent instanceof TClass) && !(parent instanceof TBuiltinClass)) {
        throw new TandemRuntimeError(`${stmt.name} extends something that is not a class`);
      }
    }
    const cls = new TClass(stmt.name, parent, env);
    if (parent && parent.isErrorClass) cls.isErrorClass = true;
    cls.closure = env;
    for (const member of stmt.members) {
      if (member.kind === 'field') {
        cls.fields.push(member);
      } else if (member.kind === 'constructor') {
        cls.constructorDef = member;
      } else if (member.kind === 'method' || member.kind === 'get' || member.kind === 'set') {
        const fn = new TFunction({
          name: member.name,
          params: member.params,
          body: member.body,
          closure: env,
          isArrow: false,
          isAsync: member.isAsync,
          isGenerator: member.isGenerator,
        });
        if (member.isStatic) {
          cls.statics.set(member.name, new TBuiltin(member.name, (args) => {
            return this.callUserFunction(fn, args, {}, ctx, undefined);
          }));
        } else {
          let slot = cls.methods.get(member.name);
          if (!slot) {
            slot = {};
            cls.methods.set(member.name, slot);
          }
          if (member.kind === 'get') slot.get = fn;
          else if (member.kind === 'set') slot.set = fn;
          else slot.fn = fn;
        }
      }
    }
    // A class with a field list also gets those fields on static side when static.
    for (const field of cls.fields) {
      if (field.isStatic) {
        const value = field.init ? this.evalExpr(field.init, env, ctx) : undefined;
        cls.statics.set(field.name, value);
      }
    }
    return cls;
  }

  findClassMember(cls, name) {
    for (let c = cls; c; c = c.parent) {
      if (c instanceof TClass) {
        const member = c.methods.get(name);
        if (member) return member;
      }
    }
    return null;
  }

  isSubclass(cls, target) {
    for (let c = cls; c; c = c.parent) {
      if (c === target) return true;
    }
    return false;
  }

  instantiate(cls, args, named, ctx) {
    if (cls instanceof TBuiltinClass) {
      return cls.construct(args, named, ctx);
    }
    if (!(cls instanceof TClass)) {
      throw new TandemRuntimeError('new needs a class');
    }
    const obj = new TObject(cls);
    if (cls.isErrorClass) {
      obj.props.set('name', cls.name);
      obj.props.set('message', '');
      obj.props.set('stack', `${cls.name}: \n    at <playground>`);
    }
    // Field initializers from the base class down.
    const chain = [];
    for (let c = cls; c; c = c.parent) if (c instanceof TClass) chain.unshift(c);
    for (const c of chain) {
      for (const field of c.fields) {
        if (field.isStatic) continue;
        const init = field.init ? this.evalExpr(field.init, c.closure, ctx) : undefined;
        if (init !== undefined || !obj.props.has(field.name)) obj.props.set(field.name, init);
      }
    }
    const ctor = this.findConstructor(cls);
    if (ctor) {
      this.callConstructor(ctor, cls, obj, args, named, ctx);
    } else if (cls.parent instanceof TClass) {
      // A derived class without a constructor forwards its arguments.
      const parentCtor = this.findConstructor(cls.parent);
      if (parentCtor) this.callConstructor(parentCtor, cls, obj, args, named, ctx);
    }
    if (cls.isErrorClass) {
      if (!obj.props.has('name') || obj.props.get('name') === undefined) obj.props.set('name', cls.name);
    }
    return obj;
  }

  findConstructor(cls) {
    for (let c = cls; c; c = c.parent) {
      if (c instanceof TClass && c.constructorDef) return { def: c.constructorDef, owner: c };
    }
    return null;
  }

  callConstructor(ctorInfo, cls, obj, args, named, ctx) {
    const { def, owner } = ctorInfo;
    const fn = new TFunction({
      name: 'constructor',
      params: def.params,
      body: def.body,
      closure: owner.closure,
      isArrow: false,
    });
    // A constructor's first parameter is the receiver (`self`).
    const rest = [obj, ...args];
    ctx.superStack.push({ parent: owner.parent, self: obj, owner });
    try {
      this.callUserFunction(fn, rest, named, ctx, obj, { allowUnboundSelf: false });
    } finally {
      ctx.superStack.pop();
    }
  }

  invokeUserMethod(member, self, args, named, ctx) {
    const fn = member.fn;
    ctx.superStack.push({ parent: self?.cls?.parent ?? null, self, owner: self?.cls });
    try {
      return this.callUserFunction(fn, [self, ...args], named, ctx, self);
    } finally {
      ctx.superStack.pop();
    }
  }

  callUserFunction(fn, args, named, ctx, self, opts = {}) {
    if (fn.isAsync) throw new TandemRuntimeError('async functions are not supported in the browser playground');
    if (fn.isGenerator) throw new TandemRuntimeError('generator functions are not supported in the browser playground');
    const callEnv = new Env(fn.closure);
    if (fn.name && fn.exprName) callEnv.define(fn.name, fn, true);
    let argIndex = 0;
    for (const param of fn.params) {
      const paramName = param.pattern.type === 'IdentPattern' ? param.pattern.name : null;
      if (param.rest) {
        const rest = args.slice(argIndex);
        argIndex = args.length;
        this.bindPattern(param.pattern, rest, callEnv, ctx, false);
        continue;
      }
      let value;
      if (argIndex < args.length) value = args[argIndex++];
      else if (paramName && Object.prototype.hasOwnProperty.call(named, paramName)) value = named[paramName];
      if (value === undefined && param.def) value = this.evalExpr(param.def, callEnv, ctx);
      if (param.pattern.type === 'IdentPattern' && param.pattern.name === 'self' && argIndex <= 1 && self !== undefined) {
        value = self;
      }
      this.bindPattern(param.pattern, value, callEnv, ctx, false);
    }
    try {
      if (fn.body.type === 'Block') {
        this.execBlock(fn.body.body, callEnv, ctx, false);
        return undefined;
      }
      return this.evalExpr(fn.body, callEnv, ctx);
    } catch (err) {
      if (err instanceof ReturnSignal) return err.value;
      throw err;
    }
  }

  // ---- members and calls ------------------------------------------------

  getMember(obj, key, ctx) {
    if (obj === null || obj === undefined) {
      throw new TandemRuntimeError(`cannot read property '${key}' of ${obj === null ? 'null' : 'undefined'}`);
    }
    if (typeof obj === 'string') return this.stringMember(obj, key, ctx);
    if (Array.isArray(obj)) return this.arrayMember(obj, key, ctx);
    if (typeof obj === 'number' || typeof obj === 'boolean') {
      if (key === 'toString') return new TBuiltin('toString', () => this.toStr(obj));
      return undefined;
    }
    if (obj instanceof TObject) {
      if (obj.props.has(key)) return obj.props.get(key);
      const member = this.findClassMember(obj.cls, key);
      if (member) {
        if (member.get) return this.callUserFunction(member.get, [obj], {}, ctx, obj);
        if (!member.fn) return undefined;
        return new TBuiltin(key, (args, named, c) => {
          ctx.superStack.push({ parent: obj.cls?.parent ?? null, self: obj, owner: obj.cls });
          try {
            return this.callUserFunction(member.fn, [obj, ...args], named, c || ctx, obj);
          } finally {
            ctx.superStack.pop();
          }
        }, obj);
      }
      if (isErrorValue(obj)) {
        const name = obj.props.get('name') ?? 'Error';
        const message = obj.props.get('message') ?? '';
        if (key === 'toString') return new TBuiltin('toString', () => (message ? `${name}: ${message}` : String(name)));
      }
      return undefined;
    }
    if (obj instanceof TMap) return this.mapMember(obj, key, ctx);
    if (obj instanceof TSet) return this.setCollectionMember(obj, key, ctx);
    if (obj instanceof TClass) {
      if (obj.statics.has(key)) return obj.statics.get(key);
      return undefined;
    }
    if (obj instanceof TBuiltinClass) {
      if (Object.prototype.hasOwnProperty.call(obj.staticProps, key)) return obj.staticProps[key];
      return undefined;
    }
    if (obj instanceof TNamespace) {
      return obj.members.get(key);
    }
    if (obj instanceof TRegex) return this.regexMember(obj, key, ctx);
    if (obj instanceof TDate) return this.dateMember(obj, key, ctx);
    if (obj instanceof TSuper) {
      if (!obj.parent) return undefined;
      for (let c = obj.parent; c; c = c.parent) {
        if (c instanceof TClass) {
          const member = c.methods.get(key);
          if (member) {
            const self = obj.self;
            const owner = c;
            if (member.get) {
              ctx.superStack.push({ parent: owner.parent, self, owner });
              try {
                return this.callUserFunction(member.get, [self], {}, ctx, self);
              } finally {
                ctx.superStack.pop();
              }
            }
            if (!member.fn) continue;
            return new TBuiltin(key, (args, named, c2) => {
              ctx.superStack.push({ parent: owner.parent, self, owner });
              try {
                return this.callUserFunction(member.fn, [self, ...args], named, c2 || ctx, self);
              } finally {
                ctx.superStack.pop();
              }
            });
          }
        }
      }
      return undefined;
    }
    if (obj instanceof TFunction || obj instanceof TBuiltin) {
      if (key === 'name') return obj.name;
      return undefined;
    }
    return undefined;
  }

  setMember(obj, key, value, ctx) {
    if (obj === null || obj === undefined) throw new TandemRuntimeError(`cannot set property '${key}' of ${obj === null ? 'null' : 'undefined'}`);
    if (Array.isArray(obj)) {
      if (key === 'length') {
        obj.length = Number(value);
        return value;
      }
      const idx = this.toIndex(key);
      if (idx !== null) {
        if (idx >= obj.length) throw new TandemRuntimeError(`array index ${idx} is out of range`);
        obj[idx] = value;
        return value;
      }
      throw new TandemRuntimeError(`cannot set property '${key}' on an array`);
    }
    if (typeof obj === 'string') throw new TandemRuntimeError('strings are immutable');
    if (obj instanceof TObject) {
      const setter = this.findClassSetter(obj.cls, key);
      if (setter) {
        this.callUserFunction(setter.set, [obj, value], {}, ctx, obj);
        return value;
      }
      obj.props.set(key, value);
      return value;
    }
    if (obj instanceof TClass) {
      obj.statics.set(key, value);
      return value;
    }
    throw new TandemRuntimeError(`cannot set property '${key}'`);
  }

  findClassSetter(cls, name) {
    for (let c = cls; c; c = c.parent) {
      if (c instanceof TClass) {
        const m = c.methods.get(name);
        if (m && m.set) return m;
      }
    }
    return null;
  }

  deleteMember(obj, key) {
    if (obj instanceof TObject) return obj.props.delete(key);
    if (obj instanceof TMap) return obj.data.delete(key);
    if (obj instanceof TSet) return obj.data.delete(key);
    return false;
  }

  toIndex(key) {
    if (typeof key === 'number') return Number.isInteger(key) ? key : null;
    if (typeof key === 'string' && /^-?\d+$/.test(key)) return Number(key);
    return null;
  }

  stringMember(str, key, ctx) {
    if (key === 'length') return [...str].length;
    const idx = this.toIndex(key);
    if (idx !== null) {
      const chars = [...str];
      if (idx < 0 || idx >= chars.length) return undefined;
      return chars[idx];
    }
    const chars = () => [...str];
    const methods = {
      toUpperCase: () => str.toUpperCase(),
      toLowerCase: () => str.toLowerCase(),
      trim: () => str.trim(),
      trimStart: () => str.trimStart(),
      trimEnd: () => str.trimEnd(),
      slice: (start = 0, end) => chars().slice(start, end).join(''),
      substring: (start = 0, end) => str.substring(start, end),
      substr: (start = 0, len) => str.substr(start, len),
      includes: (sub) => str.includes(this.toStr(sub)),
      startsWith: (sub) => str.startsWith(this.toStr(sub)),
      endsWith: (sub) => str.endsWith(this.toStr(sub)),
      indexOf: (sub) => {
        const charsArr = chars();
        return charsArr.indexOf(this.toStr(sub));
      },
      lastIndexOf: (sub) => chars().lastIndexOf(this.toStr(sub)),
      at: (i) => {
        const arr = chars();
        const n = i < 0 ? arr.length + i : i;
        return arr[n];
      },
      charAt: (i) => chars()[i] ?? '',
      charCodeAt: (i) => (chars()[i] ?? '').codePointAt(0) ?? NaN,
      codePointAt: (i) => (chars()[i] ?? '').codePointAt(0) ?? NaN,
      codePoints: () => chars().map((c) => c.codePointAt(0)),
      byteLength: () => new TextEncoder().encode(str).length,
      split: (sep, limit) => {
        if (sep instanceof TRegex) return str.split(sep.re, limit);
        return str.split(this.toStr(sep), limit);
      },
      replace: (search, replacement) => this.stringReplace(str, search, replacement, false, ctx),
      replaceAll: (search, replacement) => this.stringReplace(str, search, replacement, true, ctx),
      repeat: (n) => str.repeat(n),
      concat: (...args) => str + args.map((a) => this.toStr(a)).join(''),
      padStart: (len, pad = ' ') => str.padStart(len, this.toStr(pad)),
      padEnd: (len, pad = ' ') => str.padEnd(len, this.toStr(pad)),
      toString: () => str,
      valueOf: () => str,
      normalize: () => str.normalize(),
      match: (pattern) => {
        const re = pattern instanceof TRegex ? pattern.re : new RegExp(String(pattern));
        return str.match(re);
      },
      search: (pattern) => {
        const re = pattern instanceof TRegex ? pattern.re : new RegExp(String(pattern));
        return str.search(re);
      },
    };
    const fn = methods[key];
    if (!fn) return undefined;
    return new TBuiltin(key, (args) => {
      const result = fn(...args);
      return this.fromJs(result);
    });
  }

  stringReplace(str, search, replacement, all, ctx) {
    const isFn = replacement instanceof TFunction || replacement instanceof TBuiltin;
    let re;
    if (search instanceof TRegex) {
      re = new RegExp(search.re.source, search.flags.includes('g') ? search.flags : all ? search.flags + 'g' : search.flags);
    } else {
      const s = this.toStr(search);
      if (all) re = new RegExp(s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&'), 'g');
      else {
        if (!isFn) return str.replace(s, this.toStr(replacement));
        return str.replace(s, (m) => this.toStr(this.callValue(replacement, [m], {}, ctx)));
      }
    }
    if (!isFn) return str.replace(re, this.toStr(replacement));
    const repl = (m, ...rest) => {
      const groups = rest.slice(0, -2);
      return this.toStr(this.callValue(replacement, [m, ...groups], {}, ctx));
    };
    return str.replace(re, repl);
  }

  arrayMember(arr, key, ctx) {
    if (key === 'length') return arr.length;
    const idx = this.toIndex(key);
    if (idx !== null) {
      if (idx < 0 || idx >= arr.length) return undefined;
      return arr[idx];
    }
    const self = this;
    const cb = (fn) => (value, index, array) => {
      const result = self.callValue(fn, [value, index, array], {}, ctx);
      return result;
    };
    const methods = {
      push: (...items) => arr.push(...items),
      pop: () => arr.pop(),
      shift: () => arr.shift(),
      unshift: (...items) => arr.unshift(...items),
      at: (i) => arr.at(i),
      map: (fn) => arr.map(cb(fn)),
      filter: (fn) => arr.filter(cb(fn)),
      reduce: (...args) => {
        const fn = args[0];
        if (args.length >= 2) return arr.reduce((acc, v, i, a) => self.callValue(fn, [acc, v, i, a], {}, ctx), args[1]);
        return arr.reduce((acc, v, i, a) => self.callValue(fn, [acc, v, i, a], {}, ctx));
      },
      reduceRight: (fn, init) => arr.reduceRight((acc, v, i, a) => self.callValue(fn, [acc, v, i, a], {}, ctx), init),
      forEach: (fn) => {
        arr.forEach(cb(fn));
        return undefined;
      },
      join: (sep = ',') => arr.map((v) => (v === null || v === undefined ? '' : self.toStr(v))).join(this.toStr(sep)),
      includes: (v) => arr.includes(v),
      indexOf: (v) => arr.indexOf(v),
      lastIndexOf: (v) => arr.lastIndexOf(v),
      slice: (start, end) => arr.slice(start, end),
      concat: (...items) => arr.concat(...items.map((x) => (Array.isArray(x) ? x : [x]))),
      sort: (cmp) => {
        if (cmp) arr.sort((a, b) => Number(self.callValue(cmp, [a, b], {}, ctx)));
        else arr.sort();
        return arr;
      },
      reverse: () => arr.reverse(),
      find: (fn) => arr.find(cb(fn)),
      findIndex: (fn) => arr.findIndex(cb(fn)),
      findLast: (fn) => [...arr].reverse().find(cb(fn)),
      findLastIndex: (fn) => {
        for (let i = arr.length - 1; i >= 0; i--) if (isTruthy(self.callValue(fn, [arr[i], i, arr], {}, ctx))) return i;
        return -1;
      },
      some: (fn) => arr.some(cb(fn)),
      every: (fn) => arr.every(cb(fn)),
      flat: (depth = 1) => arr.flat(depth),
      flatMap: (fn) => arr.flatMap(cb(fn)),
      fill: (v, start, end) => arr.fill(v, start, end),
      splice: (...args) => arr.splice(...args),
      copyWithin: (...args) => arr.copyWithin(...args),
      toString: () => self.toStr(arr),
      toLocaleString: () => self.toStr(arr),
      toSorted: (cmp) => {
        const copy = [...arr];
        if (cmp) copy.sort((a, b) => Number(self.callValue(cmp, [a, b], {}, ctx)));
        else copy.sort();
        return copy;
      },
      toReversed: () => [...arr].reverse(),
      toSpliced: (...args) => {
        const copy = [...arr];
        copy.splice(...args);
        return copy;
      },
      with: (index, value) => {
        const copy = [...arr];
        const n = index < 0 ? copy.length + index : index;
        copy[n] = value;
        return copy;
      },
    };
    const fn = methods[key];
    if (fn) return new TBuiltin(key, (args) => this.fromJs(fn(...args)));
    if (key === 'toString') return new TBuiltin('toString', () => this.toStr(arr));
    return undefined;
  }

  mapMember(map, key, ctx) {
    const data = map.data;
    if (key === 'size') return data.size;
    const self = this;
    const methods = {
      get: (k) => data.get(k),
      set: (k, v) => {
        data.set(k, v);
        return map;
      },
      has: (k) => data.has(k),
      delete: (k) => data.delete(k),
      clear: () => {
        data.clear();
        return undefined;
      },
      keys: () => [...data.keys()],
      values: () => [...data.values()],
      entries: () => [...data.entries()].map(([k, v]) => [k, v]),
      forEach: (fn) => {
        for (const [k, v] of data) self.callValue(fn, [v, k, map], {}, ctx);
        return undefined;
      },
      toString: () => self.inspect(map),
    };
    if (key === 'keys' || key === 'values' || key === 'entries') return new TBuiltin(key, () => this.fromJs(methods[key]()));
    const fn = methods[key];
    if (fn) return new TBuiltin(key, (args) => this.fromJs(fn(...args)));
    return undefined;
  }

  setCollectionMember(set, key, ctx) {
    const data = set.data;
    if (key === 'size') return data.size;
    const self = this;
    const methods = {
      add: (v) => {
        data.add(v);
        return set;
      },
      has: (v) => data.has(v),
      delete: (v) => data.delete(v),
      clear: () => {
        data.clear();
        return undefined;
      },
      values: () => [...data],
      keys: () => [...data],
      entries: () => [...data].map((v) => [v, v]),
      forEach: (fn) => {
        for (const v of data) self.callValue(fn, [v, v, set], {}, ctx);
        return undefined;
      },
      union: (other) => new TSet([...data, ...this.toIterable(other, ctx)]),
      intersection: (other) => {
        const o = this.toIterable(other, ctx);
        return new TSet([...data].filter((v) => o.includes(v)));
      },
      difference: (other) => {
        const o = this.toIterable(other, ctx);
        return new TSet([...data].filter((v) => !o.includes(v)));
      },
      symmetricDifference: (other) => {
        const o = new Set(this.toIterable(other, ctx));
        const left = [...data].filter((v) => !o.has(v));
        const right = [...o].filter((v) => !data.has(v));
        return new TSet([...left, ...right]);
      },
      isSubsetOf: (other) => {
        const o = new Set(this.toIterable(other, ctx));
        return [...data].every((v) => o.has(v));
      },
      isSupersetOf: (other) => this.toIterable(other, ctx).every((v) => data.has(v)),
      isDisjointFrom: (other) => this.toIterable(other, ctx).every((v) => !data.has(v)),
      toString: () => self.inspect(set),
    };
    const fn = methods[key];
    if (fn) return new TBuiltin(key, (args) => this.fromJs(fn(...args)));
    return undefined;
  }

  regexMember(re, key, ctx) {
    if (key === 'source') return re.pattern;
    if (key === 'flags') return re.flags;
    if (key === 'global') return re.flags.includes('g');
    if (key === 'ignoreCase') return re.flags.includes('i');
    if (key === 'multiline') return re.flags.includes('m');
    if (key === 'dotAll') return re.flags.includes('s');
    if (key === 'sticky') return re.flags.includes('y');
    if (key === 'unicode') return re.flags.includes('u');
    if (key === 'lastIndex') return re.re.lastIndex;
    const methods = {
      test: (s) => re.re.test(this.toStr(s)),
      exec: (s) => {
        re.re.lastIndex = 0;
        const m = re.re.exec(this.toStr(s));
        if (!m) return null;
        const out = [...m];
        if (m.groups) {
          const g = new TObject();
          for (const [k, v] of Object.entries(m.groups)) g.props.set(k, v ?? undefined);
          out.groups = g;
        }
        return this.fromJs(out);
      },
      toString: () => `/${re.pattern}/${re.flags}`,
    };
    const fn = methods[key];
    if (fn) return new TBuiltin(key, (args) => this.fromJs(fn(...args)));
    return undefined;
  }

  dateMember(date, key) {
    const d = new Date(date.time);
    if (key === 'getTime') return new TBuiltin('getTime', () => date.time);
    if (key === 'toISOString') return new TBuiltin('toISOString', () => d.toISOString());
    if (key === 'toString') return new TBuiltin('toString', () => d.toString());
    if (key === 'getFullYear') return new TBuiltin('getFullYear', () => d.getFullYear());
    if (key === 'getMonth') return new TBuiltin('getMonth', () => d.getMonth());
    if (key === 'getDate') return new TBuiltin('getDate', () => d.getDate());
    return undefined;
  }

  callValue(fn, args, named = {}, ctx) {
    if (fn instanceof TBuiltin) {
      return fn.fn(args, named, ctx);
    }
    if (fn instanceof TFunction) {
      ctx.selfStack.push(undefined);
      try {
        return this.callUserFunction(fn, args, named, ctx, undefined);
      } finally {
        ctx.selfStack.pop();
      }
    }
    if (fn instanceof TClass) {
      return this.instantiate(fn, args, named, ctx);
    }
    if (fn instanceof TBuiltinClass) {
      return fn.construct(args, named, ctx);
    }
    throw new TandemRuntimeError(`${this.toStr(fn)} is not a function`);
  }

  fromJs(v) {
    if (v === null || v === undefined) return v === undefined ? undefined : null;
    if (v instanceof TObject || v instanceof TMap || v instanceof TSet || v instanceof TDate || v instanceof TRegex || v instanceof TNamespace || v instanceof TClass || v instanceof TBuiltinClass || v instanceof TFunction || v instanceof TBuiltin || v instanceof TSuper) return v;
    if (Array.isArray(v)) {
      const arr = v.map((x) => this.fromJs(x));
      if (v.groups) {
        const g = new TObject();
        for (const [k, val] of Object.entries(v.groups)) g.props.set(k, val ?? undefined);
        arr.groups = g;
      }
      return arr;
    }
    if (v instanceof RegExp) return v;
    if (typeof v === 'object') {
      const obj = new TObject();
      for (const [k, val] of Object.entries(v)) obj.props.set(k, this.fromJs(val));
      return obj;
    }
    return v;
  }

  toJs(v, seen = new Set()) {
    if (v === null || v === undefined) return null;
    if (v instanceof TEnumValue) return v.value;
    if (typeof v !== 'object') return v;
    if (Array.isArray(v)) {
      if (seen.has(v)) return null;
      seen.add(v);
      const out = v.map((x) => this.toJs(x, seen));
      seen.delete(v);
      return out;
    }
    if (v instanceof TObject) {
      if (seen.has(v)) return null;
      seen.add(v);
      const out = {};
      for (const [k, val] of v.props) {
        if (k.startsWith('__')) continue;
        if (val === undefined) continue;
        out[k] = this.toJs(val, seen);
      }
      seen.delete(v);
      return out;
    }
    if (v instanceof TMap) {
      const out = {};
      for (const [k, val] of v.data) out[this.toStr(k)] = this.toJs(val, seen);
      return out;
    }
    if (v instanceof TSet) return [...v.data].map((x) => this.toJs(x, seen));
    if (typeof v === 'number' || typeof v === 'string' || typeof v === 'boolean') return v;
    return null;
  }

  // ---- expressions ------------------------------------------------------

  evalExpr(node, env, ctx) {
    this.step();
    switch (node.type) {
      case 'Literal':
        return node.value;
      case 'Template': {
        let out = node.strings[0] ?? '';
        for (let i = 0; i < node.exprs.length; i++) {
          out += this.toStr(this.evalExpr(node.exprs[i], env, ctx));
          out += node.strings[i + 1] ?? '';
        }
        return out;
      }
      case 'Regex':
        return new TRegex(node.pattern, node.flags);
      case 'Ident':
        return this.lookup(env, node.name, ctx);
      case 'ArrayLiteral': {
        const arr = [];
        for (const el of node.elements) {
          if (el === null) {
            arr.push(undefined);
            continue;
          }
          const value = this.evalExpr(el.expr, env, ctx);
          if (el.spread) arr.push(...this.toIterable(value, ctx));
          else arr.push(value);
        }
        return arr;
      }
      case 'ObjectLiteral': {
        const obj = new TObject();
        for (const prop of node.props) {
          if (prop.kind === 'spread') {
            const src = this.evalExpr(prop.value, env, ctx);
            if (src instanceof TObject) {
              for (const [k, v] of src.props) obj.props.set(k, v);
            } else if (src instanceof TNamespace) {
              for (const [k, v] of src.members) obj.props.set(k, v);
            } else if (Array.isArray(src)) {
              src.forEach((v, i) => obj.props.set(String(i), v));
            }
            continue;
          }
          const key = prop.computed ? this.toPropertyKey(this.evalExpr(prop.keyNode, env, ctx)) : String(prop.key);
          const value = this.evalExpr(prop.value, env, ctx);
          if (value instanceof TFunction && prop.value.type === 'FunctionExpr') value.bodyIsObjectMethod = true;
          obj.props.set(key, value);
        }
        return obj;
      }
      case 'FunctionExpr': {
        const fn = new TFunction({
          name: node.name,
          params: node.params,
          body: node.body,
          closure: env,
          isArrow: false,
          isMethod: !!node.isMethod,
          exprName: !!node.name,
          isAsync: node.isAsync,
          isGenerator: node.isGenerator,
        });
        return fn;
      }
      case 'Arrow': {
        return new TFunction({
          name: null,
          params: node.params,
          body: node.body,
          closure: env,
          isArrow: true,
          isAsync: node.isAsync,
        });
      }
      case 'Unary':
        return this.evalUnary(node, env, ctx);
      case 'Update':
        return this.evalUpdate(node, env, ctx);
      case 'Binary':
        return this.evalBinary(node, env, ctx);
      case 'Logical':
      case 'Conditional':
      case 'Assign':
        return this.evalLogicalOrAssign(node, env, ctx);
      case 'Member':
        return this.evalMember(node, env, ctx);
      case 'Call':
        return this.evalCall(node, env, ctx);
      case 'New':
        return this.evalNew(node, env, ctx);
      case 'Await':
        throw new TandemRuntimeError('async/await is not supported in the browser playground');
      case 'Yield':
        throw new TandemRuntimeError('generators are not supported in the browser playground');
      case 'KindOf':
        return kindOf(this.evalExpr(node.arg, env, ctx));
      case 'As':
        return this.evalExpr(node.expr, env, ctx);
      case 'Super':
        return this.evalSuper(env, ctx);
      case 'SuperCall':
        return this.evalSuperCall(node, env, ctx);
      default:
        throw new TandemRuntimeError(`unsupported expression '${node.type}'`);
    }
  }

  evalLogicalOrAssign(node, env, ctx) {
    switch (node.type) {
      case 'Conditional': {
        const test = this.evalExpr(node.test, env, ctx);
        return isTruthy(test) ? this.evalExpr(node.consequent, env, ctx) : this.evalExpr(node.alternate, env, ctx);
      }
      case 'Logical': {
        const left = this.evalExpr(node.left, env, ctx);
        if (node.op === '&&') return isTruthy(left) ? this.evalExpr(node.right, env, ctx) : left;
        if (node.op === '||') return isTruthy(left) ? left : this.evalExpr(node.right, env, ctx);
        if (node.op === '??') return left === null || left === undefined ? this.evalExpr(node.right, env, ctx) : left;
        return left;
      }
      case 'Assign':
        return this.evalAssign(node, env, ctx);
      default:
        throw new TandemRuntimeError(`unsupported expression '${node.type}'`);
    }
  }

  evalAssign(node, env, ctx) {
    const { op, left, right } = node;
    if (left.type === 'Ident') {
      const current = op === '=' ? undefined : this.evaluateRef(left, env, ctx);
      let value = this.evalExpr(right, env, ctx);
      if (op !== '=') value = this.applyCompound(op, current, value);
      this.assign(env, left.name, value);
      return value;
    }
    if (left.type === 'Member') {
      const obj = this.evalExpr(left.object, env, ctx);
      const key = left.computed ? this.toPropertyKey(this.evalExpr(left.property, env, ctx)) : left.property.value;
      const current = op === '=' ? undefined : this.getMember(obj, key, ctx);
      let value = this.evalExpr(right, env, ctx);
      if (op !== '=') value = this.applyCompound(op, current, value);
      this.setMember(obj, key, value, ctx);
      return value;
    }
    throw new TandemRuntimeError('invalid assignment target');
  }

  applyCompound(op, a, b) {
    const base = op.slice(0, -1);
    if (op === '&&=') return isTruthy(a) ? b : a;
    if (op === '||=') return isTruthy(a) ? a : b;
    if (op === '??=') return a === null || a === undefined ? b : a;
    return this.applyBinary(base, a, b);
  }

  evaluateRef(target, env, ctx) {
    if (target.type === 'Ident') return this.lookup(env, target.name, ctx);
    if (target.type === 'Member') {
      const obj = this.evalExpr(target.object, env, ctx);
      const key = target.computed ? this.toPropertyKey(this.evalExpr(target.property, env, ctx)) : target.property.value;
      return this.getMember(obj, key, ctx);
    }
    throw new TandemRuntimeError('invalid assignment target');
  }

  evalUnary(node, env, ctx) {
    if (node.op === 'delete') {
      if (node.arg.type === 'Member') {
        const obj = this.evalExpr(node.arg.object, env, ctx);
        const key = node.arg.computed ? this.toPropertyKey(this.evalExpr(node.arg.property, env, ctx)) : node.arg.property.value;
        return this.deleteMember(obj, key);
      }
      return true;
    }
    const value = this.evalExpr(node.arg, env, ctx);
    switch (node.op) {
      case '-':
        return -this.asNumber(value);
      case '+':
        return +this.asNumber(value);
      case '!':
        return !isTruthy(value);
      case '~':
        return ~this.asNumber(value);
      case 'typeof':
        return kindOf(value);
      default:
        throw new TandemRuntimeError(`unsupported unary operator '${node.op}'`);
    }
  }

  evalUpdate(node, env, ctx) {
    const delta = node.op === '++' ? 1 : -1;
    if (node.arg.type === 'Ident') {
      const current = this.asNumber(this.lookup(env, node.arg.name, ctx));
      this.assign(env, node.arg.name, current + delta);
      return node.prefix ? current + delta : current;
    }
    if (node.arg.type === 'Member') {
      const obj = this.evalExpr(node.arg.object, env, ctx);
      const key = node.arg.computed ? this.toPropertyKey(this.evalExpr(node.arg.property, env, ctx)) : node.arg.property.value;
      const current = this.asNumber(this.getMember(obj, key, ctx));
      this.setMember(obj, key, current + delta, ctx);
      return node.prefix ? current + delta : current;
    }
    throw new TandemRuntimeError('invalid update target');
  }

  evalBinary(node, env, ctx) {
    const op = node.op;
    if (op === '&&' || op === '||' || op === '??') {
      return this.evalLogicalOrAssign({ type: 'Logical', op, left: node.left, right: node.right }, env, ctx);
    }
    if (op === 'is') {
      const left = this.evalExpr(node.left, env, ctx);
      const right = this.evalExpr(node.right, env, ctx);
      if (right instanceof TClass) {
        return left instanceof TObject && this.isSubclass(left.cls, right);
      }
      if (right instanceof TBuiltinClass) {
        if (right.name === 'Error') return isErrorValue(left) || (left instanceof TObject && left.cls?.name?.endsWith('Error'));
        return false;
      }
      return false;
    }
    const a = this.evalExpr(node.left, env, ctx);
    const b = this.evalExpr(node.right, env, ctx);
    return this.applyBinary(op, a, b);
  }

  applyBinary(op, a, b) {
    switch (op) {
      case '+':
        if (typeof a === 'string' || typeof b === 'string') return this.toStr(a) + this.toStr(b);
        return this.asNumber(a) + this.asNumber(b);
      case '-':
        return this.asNumber(a) - this.asNumber(b);
      case '*':
        return this.asNumber(a) * this.asNumber(b);
      case '/':
        return this.asNumber(a) / this.asNumber(b);
      case '%':
        return this.asNumber(a) % this.asNumber(b);
      case '**':
        return this.asNumber(a) ** this.asNumber(b);
      case '<':
        if (typeof a === 'string' && typeof b === 'string') return a < b;
        return this.asNumber(a) < this.asNumber(b);
      case '<=':
        if (typeof a === 'string' && typeof b === 'string') return a <= b;
        return this.asNumber(a) <= this.asNumber(b);
      case '>':
        if (typeof a === 'string' && typeof b === 'string') return a > b;
        return this.asNumber(a) > this.asNumber(b);
      case '>=':
        if (typeof a === 'string' && typeof b === 'string') return a >= b;
        return this.asNumber(a) >= this.asNumber(b);
      case '==':
      case '===':
        return this.strictEquals(a, b);
      case '!=':
      case '!==':
        return !this.strictEquals(a, b);
      case '&':
        return this.asNumber(a) & this.asNumber(b);
      case '|':
        return this.asNumber(a) | this.asNumber(b);
      case '^':
        return this.asNumber(a) ^ this.asNumber(b);
      case '<<':
        return this.asNumber(a) << this.asNumber(b);
      case '>>':
        return this.asNumber(a) >> this.asNumber(b);
      case '>>>':
        return this.asNumber(a) >>> this.asNumber(b);
      case 'in': {
        const key = this.toPropertyKey(a);
        if (b instanceof TObject) return b.props.has(key) || !!this.findClassMember(b.cls, key);
        if (b instanceof TMap) return b.data.has(key);
        if (Array.isArray(b)) return Number.isInteger(Number(key)) && Number(key) >= 0 && Number(key) < b.length;
        if (b instanceof TNamespace) return b.members.has(key);
        return false;
      }
      default:
        throw new TandemRuntimeError(`unsupported operator '${op}'`);
    }
  }

  asNumber(v) {
    if (v instanceof TEnumValue) return v.value;
    if (typeof v === 'number') return v;
    if (typeof v === 'boolean') return v ? 1 : 0;
    if (v === null) return 0;
    if (typeof v === 'string' && v.trim() !== '' && !Number.isNaN(Number(v))) return Number(v);
    throw new TandemRuntimeError(`expected a number, got ${kindOf(v)}`);
  }

  toPropertyKey(v) {
    if (typeof v === 'string') return v;
    if (typeof v === 'number') return String(v);
    return this.toStr(v);
  }

  evalMember(node, env, ctx) {
    const obj = this.evalExpr(node.object, env, ctx);
    if (node.optional && (obj === null || obj === undefined)) return undefined;
    const key = node.computed ? this.toPropertyKey(this.evalExpr(node.property, env, ctx)) : node.property.value;
    return this.getMember(obj, key, ctx);
  }

  evalArgs(argsNode, env, ctx) {
    const positional = [];
    for (const arg of argsNode.positional) {
      const value = this.evalExpr(arg.expr, env, ctx);
      if (arg.spread) positional.push(...this.toIterable(value, ctx));
      else positional.push(value);
    }
    const named = {};
    for (const arg of argsNode.named) {
      named[arg.name] = this.evalExpr(arg.value, env, ctx);
    }
    return { positional, named };
  }

  evalCall(node, env, ctx) {
    const { positional, named } = this.evalArgs(node.args, env, ctx);
    if (node.callee.type === 'Member') {
      const memberNode = node.callee;
      const obj = this.evalExpr(memberNode.object, env, ctx);
      if ((memberNode.optional || node.optional) && (obj === null || obj === undefined)) return undefined;
      const key = memberNode.computed ? this.toPropertyKey(this.evalExpr(memberNode.property, env, ctx)) : memberNode.property.value;
      const fn = this.getMember(obj, key, ctx);
      if (fn === undefined || fn === null) {
        throw new TandemRuntimeError(`${this.toStr(obj)}.${key} is not a function`);
      }
      return this.callValue(fn, positional, named, ctx);
    }
    const callee = this.evalExpr(node.callee, env, ctx);
    if (node.optional && (callee === null || callee === undefined)) return undefined;
    return this.callValue(callee, positional, named, ctx);
  }

  evalNew(node, env, ctx) {
    const callee = this.evalExpr(node.callee, env, ctx);
    const { positional, named } = this.evalArgs(node.args, env, ctx);
    if (callee instanceof TClass) return this.instantiate(callee, positional, named, ctx);
    if (callee instanceof TBuiltinClass) return callee.construct(positional, named, ctx);
    throw new TandemRuntimeError(`${this.toStr(callee)} is not a class`);
  }

  evalSuper(env, ctx) {
    const frame = ctx.superStack[ctx.superStack.length - 1];
    if (!frame) throw new TandemRuntimeError("'super' is only valid inside a class");
    const { parent, self } = frame;
    if (!parent) throw new TandemRuntimeError('this class has no parent');
    return new TSuper(parent, self);
  }

  evalSuperCall(node, env, ctx) {
    const frame = ctx.superStack[ctx.superStack.length - 1];
    if (!frame) throw new TandemRuntimeError("'super()' is only valid inside a constructor");
    const { parent, self } = frame;
    const { positional, named } = this.evalArgs(node.args, env, ctx);
    if (!parent) throw new TandemRuntimeError('this class has no parent');
    if (parent instanceof TBuiltinClass) {
      if (parent.name === 'Error') {
        const message = positional.length ? this.toStr(positional[0]) : '';
        self.props.set('message', message);
        if (!self.props.has('name') || self.props.get('name') === undefined || self.props.get('name') === 'Error') {
          self.props.set('name', self.cls?.name ?? 'Error');
        }
        if (!self.props.has('stack')) self.props.set('stack', `${self.props.get('name')}: ${message}\n    at <playground>`);
        return undefined;
      }
      return parent.construct(positional, named, ctx);
    }
    const ctor = this.findConstructor(parent);
    if (ctor) this.callConstructor(ctor, self.cls, self, positional, named, ctx);
    return undefined;
  }

  // ---- globals ----------------------------------------------------------

  installGlobals() {
    const g = this.globals;
    const define = (name, value) => g.define(name, value, true);
    const builtin = (name, fn) => new TBuiltin(name, fn);
    const gctx = { interp: this, selfStack: [], superStack: [], classStack: [] };
    define('NaN', NaN);
    define('Infinity', Infinity);

    const printValue = (a) => {
      if (typeof a === 'string' || typeof a === 'number' || typeof a === 'boolean' || a === null || a === undefined) return this.toStr(a);
      return this.inspect(a);
    };
    define('print', builtin('print', (args) => {
      this.write(args.map(printValue).join(' '));
      return undefined;
    }));
    define('println', builtin('println', (args) => {
      this.write(`${args.map(printValue).join(' ')}\n`);
      return undefined;
    }));
    define('String', builtin('String', (args) => (args.length ? this.toStr(args[0]) : '')));
    define('Number', builtin('Number', (args) => (args.length ? Number(args[0]) : 0)));
    define('Boolean', builtin('Boolean', (args) => isTruthy(args[0])));
    define('parseInt', builtin('parseInt', (args) => parseInt(String(args[0]), args[1])));
    define('parseFloat', builtin('parseFloat', (args) => parseFloat(String(args[0]))));
    define('isNaN', builtin('isNaN', (args) => Number.isNaN(Number(args[0]))));
    define('isFinite', builtin('isFinite', (args) => Number.isFinite(Number(args[0]))));
    define('assert', builtin('assert', (args) => {
      if (!isTruthy(args[0])) throw new ThrowSignal(this.errorObject('AssertionError', args[1] ? this.toStr(args[1]) : 'assertion failed'));
      return undefined;
    }));

    const math = new TNamespace('Math');
    for (const [k, v] of Object.entries({
      E: Math.E, LN2: Math.LN2, LN10: Math.LN10, LOG2E: Math.LOG2E, LOG10E: Math.LOG10E,
      PI: Math.PI, SQRT1_2: Math.SQRT1_2, SQRT2: Math.SQRT2,
    })) math.members.set(k, v);
    for (const fnName of [
      'abs', 'ceil', 'floor', 'round', 'trunc', 'sign', 'sqrt', 'cbrt', 'pow', 'max', 'min',
      'random', 'exp', 'expm1', 'log', 'log1p', 'log2', 'log10', 'sin', 'cos', 'tan', 'asin',
      'acos', 'atan', 'atan2', 'sinh', 'cosh', 'tanh', 'asinh', 'acosh', 'atanh', 'hypot',
      'fround', 'clz32', 'imul',
    ]) {
      math.members.set(fnName, builtin(`Math.${fnName}`, (args) => Math[fnName](...args.map((a) => Number(a)))));
    }
    define('Math', math);

    const json = new TNamespace('JSON');
    json.members.set('stringify', builtin('JSON.stringify', (args) => {
      const value = this.toJs(args[0]);
      let space;
      if (args.length >= 3) space = args[2];
      else if (typeof args[1] === 'number' || typeof args[1] === 'string') space = args[1];
      const out = JSON.stringify(value, null, space);
      return out === undefined ? undefined : out;
    }));
    json.members.set('parse', builtin('JSON.parse', (args) => {
      try {
        return this.fromJs(JSON.parse(this.toStr(args[0])));
      } catch (err) {
        throw new ThrowSignal(this.errorObject('SyntaxError', `JSON.parse: ${err.message}`));
      }
    }));
    define('JSON', json);

    const objNs = new TNamespace('Object');
    objNs.members.set('keys', builtin('Object.keys', (args) => this.fromJs(this.ownKeys(args[0]))));
    objNs.members.set('values', builtin('Object.values', (args) => this.fromJs(this.ownKeys(args[0]).map((k) => this.getMember(args[0], k, gctx)))));
    objNs.members.set('entries', builtin('Object.entries', (args) => this.fromJs(this.ownKeys(args[0]).map((k) => [k, this.getMember(args[0], k, gctx)]))));
    objNs.members.set('fromEntries', builtin('Object.fromEntries', (args) => {
      const out = new TObject();
      for (const pair of this.toIterable(args[0], gctx)) {
        if (Array.isArray(pair)) out.props.set(this.toStr(pair[0]), pair[1]);
      }
      return out;
    }));
    objNs.members.set('hasOwn', builtin('Object.hasOwn', (args) => {
      const obj = args[0];
      const key = this.toPropertyKey(args[1]);
      if (obj instanceof TObject) return obj.props.has(key);
      return Object.prototype.hasOwnProperty.call(obj, key);
    }));
    objNs.members.set('assign', builtin('Object.assign', (args) => {
      const target = args[0];
      for (let i = 1; i < args.length; i++) {
        const src = args[i];
        if (src instanceof TObject) for (const [k, v] of src.props) target.props.set(k, v);
      }
      return target;
    }));
    objNs.members.set('is', builtin('Object.is', (args) => Object.is(args[0], args[1])));
    define('Object', objNs);

    const arrNs = new TNamespace('Array');
    arrNs.members.set('isArray', builtin('Array.isArray', (args) => Array.isArray(args[0])));
    arrNs.members.set('of', builtin('Array.of', (args) => [...args]));
    arrNs.members.set('from', builtin('Array.from', (args) => {
      const src = args[0];
      if (typeof src === 'string') return [...src];
      if (src instanceof TMap) return [...src.data.entries()].map(([k, v]) => [k, v]);
      if (src instanceof TSet) return [...src.data];
      const items = this.toIterable(src, gctx);
      return args[1] ? items.map((v, i) => this.callValue(args[1], [v, i], {}, gctx)) : items;
    }));
    define('Array', arrNs);

    // Map / Set
    const mapClass = new TBuiltinClass('Map', (args) => {
      const iterable = args[0];
      if (iterable === undefined) return new TMap();
      const items = this.toIterable(iterable, gctx);
      const m = new TMap();
      for (const item of items) {
        if (Array.isArray(item)) m.data.set(item[0], item[1]);
        else if (item instanceof TObject) m.data.set(this.getMember(item, '0', gctx), this.getMember(item, '1', gctx));
      }
      return m;
    }, {
      groupBy: builtin('Map.groupBy', (args) => {
        const items = this.toIterable(args[0], gctx);
        const out = new TMap();
        for (const item of items) {
          const key = this.callValue(args[1], [item], {}, gctx);
          if (!out.data.has(key)) out.data.set(key, []);
          out.data.get(key).push(item);
        }
        return out;
      }),
    });
    define('Map', mapClass);

    const setClass = new TBuiltinClass('Set', (args) => {
      if (args[0] === undefined) return new TSet();
      return new TSet(this.toIterable(args[0], gctx));
    });
    define('Set', setClass);

    // Error hierarchy
    const errorClass = new TBuiltinClass('Error', (args) => {
      const instance = this.errorObject('Error', args[0] !== undefined ? this.toStr(args[0]) : '');
      return instance;
    }, {
      isError: builtin('Error.isError', (args) => isErrorValue(args[0]) || (args[0] instanceof TObject && args[0].cls?.isErrorClass === true)),
    });
    errorClass.isErrorClass = true;
    define('Error', errorClass);
    for (const name of ['TypeError', 'RangeError', 'SyntaxError', 'ReferenceError', 'EvalError', 'URIError', 'AggregateError']) {
      const ctor = new TBuiltinClass(name, (args) => {
        const message = name === 'AggregateError' ? (args[1] !== undefined ? this.toStr(args[1]) : '') : args[0] !== undefined ? this.toStr(args[0]) : '';
        return this.errorObject(name, message);
      }, {});
      ctor.isErrorClass = true;
      define(name, ctor);
    }

    // Date (minimal)
    const dateNow = builtin('Date.now', () => Date.now());
    const dateClass = new TBuiltinClass('Date', (args) => {
      if (args.length === 0) return new TDate(Date.now());
      if (typeof args[0] === 'string') return new TDate(Date.parse(args[0]));
      return new TDate(Number(args[0]));
    }, { now: dateNow, parse: builtin('Date.parse', (args) => Date.parse(this.toStr(args[0]))) });
    define('Date', dateClass);

    // Timers are synchronous no-ops in the interpreter; async is out of scope.
    define('delay', builtin('delay', () => {
      throw new TandemRuntimeError('async/await is not supported in the browser playground');
    }));

    // TOON codec
    const toon = new TNamespace('TOON');
    toon.members.set('stringify', builtin('TOON.stringify', (args) => {
      const value = this.toJs(args[0]);
      const opts = args[1] instanceof TObject ? this.toJs(args[1]) : {};
      return toonStringify(value, opts || {});
    }));
    toon.members.set('parse', builtin('TOON.parse', (args) => {
      try {
        return this.fromJs(toonParse(this.toStr(args[0]), {}));
      } catch (err) {
        throw new ThrowSignal(this.errorObject('Error', `toon: ${err.message}`));
      }
    }));
    define('TOON', toon);
  }

  errorObject(name, message) {
    const obj = new TObject(null);
    obj.cls = { isErrorClass: true, name, methods: new Map(), parent: null };
    obj.props.set('name', name);
    obj.props.set('message', message);
    obj.props.set('stack', `${name}: ${message}\n    at <playground>`);
    return obj;
  }
}

function formatNumber(n) {
  if (Object.is(n, -0)) return '0';
  return String(n);
}
