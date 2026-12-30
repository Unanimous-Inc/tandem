// Recursive-descent parser for the Tandem language subset the browser
// playground runs. Type annotations are parsed and discarded: the playground
// evaluates dynamically, so the annotations carry no weight at run time.

import { tokenize, TandemSyntaxError } from './lexer.js';

const ASSIGN_OPS = new Set(['=', '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '<<=', '>>=', '>>>=', '**=', '&&=', '||=', '??=']);

export function parse(source) {
  return new Parser(tokenize(source)).parseProgram();
}

class Parser {
  constructor(tokens) {
    this.tokens = tokens;
    this.pos = 0;
  }

  peek(offset = 0) {
    return this.tokens[Math.min(this.pos + offset, this.tokens.length - 1)];
  }

  at(value, offset = 0) {
    const t = this.peek(offset);
    return t && (t.type === 'punc' || t.type === 'kw' || t.type === 'ident') && t.value === value;
  }

  atType(type, offset = 0) {
    const t = this.peek(offset);
    return t && t.type === type;
  }

  atPunc(value, offset = 0) {
    const t = this.peek(offset);
    return t && t.type === 'punc' && t.value === value;
  }

  consume() {
    return this.tokens[this.pos++];
  }

  eat(value) {
    if (this.at(value)) return this.consume();
    return null;
  }

  expect(value) {
    if (this.at(value)) return this.consume();
    this.error(`Expected '${value}'`);
  }

  expectPunc(value) {
    if (this.atPunc(value)) return this.consume();
    this.error(`Expected '${value}'`);
  }

  error(message, tok = this.peek()) {
    throw new TandemSyntaxError(message, tok?.line ?? 0, tok?.col ?? 0);
  }

  ident() {
    const t = this.peek();
    if (t && (t.type === 'ident' || (t.type === 'kw' && (t.value === 'get' || t.value === 'set')))) {
      this.consume();
      return t.value;
    }
    if (t && t.type === 'kw') {
      this.consume();
      return t.value;
    }
    this.error(`Expected an identifier, found '${t ? t.value : 'end of input'}'`);
  }

  semi() {
    if (this.atPunc(';')) this.consume();
  }

  parseProgram() {
    const body = [];
    while (!this.atType('eof')) {
      if (this.eat(';')) continue;
      body.push(this.parseStatement());
    }
    return { type: 'Program', body };
  }

  parseBlock() {
    this.expectPunc('{');
    const body = [];
    while (!this.atPunc('}')) {
      if (this.atType('eof')) this.error('Unterminated block');
      if (this.eat(';')) continue;
      body.push(this.parseStatement());
    }
    this.expectPunc('}');
    return { type: 'Block', body };
  }

  // ---- types (parsed and discarded) -------------------------------------

  skipTypeArgs() {
    if (!this.atPunc('<')) return;
    let depth = 0;
    while (!this.atType('eof')) {
      const t = this.consume();
      if (t.type === 'punc') {
        if (t.value === '<') depth++;
        else if (t.value === '>') {
          depth--;
          if (depth === 0) return;
        } else if (t.value === '>>') {
          depth -= 2;
          if (depth <= 0) return;
        } else if (t.value === '>>>') {
          depth -= 3;
          if (depth <= 0) return;
        }
      }
    }
    this.error('Unterminated generic type arguments');
  }

  parseType() {
    this.parseUnionType();
  }

  parseUnionType() {
    this.eat('|');
    this.parseIntersectionType();
    while (this.atPunc('|')) {
      this.consume();
      this.parseIntersectionType();
    }
  }

  parseIntersectionType() {
    this.parseTypePrimary();
    while (this.atPunc('&')) {
      this.consume();
      this.parseTypePrimary();
    }
  }

  parseTypePrimary() {
    const t = this.peek();
    if (!t) return;
    if (this.atPunc('(')) {
      this.skipBalancedParens();
      if (this.atPunc('=>')) {
        this.consume();
        this.parseType();
      }
      return;
    }
    if (this.atPunc('{')) {
      this.skipBalancedBraces();
      return;
    }
    if (this.atPunc('[')) {
      this.consume();
      while (!this.atPunc(']') && !this.atType('eof')) {
        this.parseType();
        if (!this.eat(',')) break;
      }
      this.expectPunc(']');
      this.suffixes();
      return;
    }
    if (t.type === 'kw' && (t.value === 'true' || t.value === 'false' || t.value === 'null' || t.value === 'undefined')) {
      this.consume();
      return;
    }
    if (t.type === 'kw' && t.value === 'fn') {
      this.consume();
      return;
    }
    if (t.type === 'str' || t.type === 'num') {
      this.consume();
      return;
    }
    if (this.atPunc('-')) {
      this.consume();
      if (this.atType('num')) this.consume();
      return;
    }
    if (this.atPunc('...')) {
      this.consume();
      this.parseType();
      return;
    }
    if (this.atPunc('*')) {
      this.consume();
      return;
    }
    if (t.type === 'ident' || t.type === 'kw') {
      const word = t.value;
      if ((word === 'typeof' || word === 'keyof' || word === 'readonly' || word === 'infer' || word === 'unique') && t.type === 'ident') {
        this.consume();
        this.parseType();
        return;
      }
      this.consume();
      while (this.atPunc('.')) {
        this.consume();
        if (this.atType('ident') || this.atType('kw')) this.consume();
      }
      if (this.atPunc('<')) this.skipTypeArgs();
      this.suffixes();
      return;
    }
    this.consume();
  }

  suffixes() {
    for (;;) {
      if (this.atPunc('[') && this.atPunc(']', 1)) {
        this.consume();
        this.consume();
      } else if (this.atPunc('?')) {
        this.consume();
      } else {
        return;
      }
    }
  }

  skipBalancedParens() {
    this.expectPunc('(');
    let depth = 1;
    while (!this.atType('eof') && depth > 0) {
      const t = this.consume();
      if (t.type === 'punc' && t.value === '(') depth++;
      else if (t.type === 'punc' && t.value === ')') depth--;
    }
  }

  skipBalancedBraces() {
    this.expectPunc('{');
    let depth = 1;
    while (!this.atType('eof') && depth > 0) {
      const t = this.consume();
      if (t.type === 'punc' && t.value === '{') depth++;
      else if (t.type === 'punc' && t.value === '}') depth--;
    }
  }

  // ---- patterns and parameters -----------------------------------------

  parsePattern() {
    if (this.atPunc('{')) {
      this.consume();
      const props = [];
      while (!this.atPunc('}') && !this.atType('eof')) {
        if (this.atPunc('...')) {
          this.consume();
          props.push({ rest: true, target: this.parsePattern() });
        } else {
          let key;
          let computed = false;
          if (this.atPunc('[')) {
            this.consume();
            key = this.parseExpression();
            this.expectPunc(']');
            computed = true;
          } else {
            const k = this.consume();
            key = k.type === 'str' || k.type === 'num' ? { type: 'Literal', value: k.value } : { type: 'Literal', value: k.value };
          }
          let target;
          if (this.eat(':')) {
            target = this.parsePattern();
          } else {
            if (computed) this.error('Computed destructuring keys need a target');
            target = { type: 'IdentPattern', name: key.value };
          }
          let def = null;
          if (this.eat('=')) def = this.parseAssignment();
          props.push({ key, computed, target, def });
        }
        if (!this.eat(',')) break;
      }
      this.expectPunc('}');
      return { type: 'ObjectPattern', props };
    }
    if (this.atPunc('[')) {
      this.consume();
      const elements = [];
      while (!this.atPunc(']') && !this.atType('eof')) {
        if (this.atPunc(',')) {
          this.consume();
          elements.push(null);
          continue;
        }
        if (this.atPunc('...')) {
          this.consume();
          const target = this.parsePattern();
          elements.push({ rest: true, target });
        } else {
          const target = this.parsePattern();
          let def = null;
          if (this.eat('=')) def = this.parseAssignment();
          elements.push({ target, def });
        }
        if (!this.eat(',')) break;
      }
      this.expectPunc(']');
      return { type: 'ArrayPattern', elements };
    }
    const name = this.ident();
    return { type: 'IdentPattern', name };
  }

  parseParams() {
    this.expectPunc('(');
    const params = [];
    while (!this.atPunc(')') && !this.atType('eof')) {
      let rest = false;
      if (this.eat('...')) rest = true;
      const pattern = this.parsePattern();
      const optional = !!this.eat('?');
      let typeAnnotation = null;
      if (this.eat(':')) typeAnnotation = this.parseType();
      let def = null;
      if (this.eat('=')) def = this.parseAssignment();
      params.push({ pattern, rest, optional, def, typeAnnotation });
      if (!this.eat(',')) break;
    }
    this.expectPunc(')');
    return params;
  }

  paramNames(params) {
    return params.map((p) => (p.pattern.type === 'IdentPattern' ? p.pattern.name : null));
  }

  // ---- statements -------------------------------------------------------

  parseStatement() {
    const t = this.peek();
    if (this.atPunc('{')) return this.parseBlock();
    if (t.type === 'kw') {
      switch (t.value) {
        case 'let':
        case 'const':
          return this.parseVarDecl();
        case 'fn':
          return this.parseFnDecl({});
        case 'async':
          if (this.at('fn', 1)) {
            this.consume();
            return this.parseFnDecl({ isAsync: true });
          }
          break;
        case 'class':
          return this.parseClassDecl();
        case 'if':
          return this.parseIf();
        case 'while':
          return this.parseWhile();
        case 'do':
          return this.parseDoWhile();
        case 'for':
          return this.parseFor();
        case 'switch':
          return this.parseSwitch();
        case 'try':
          return this.parseTry();
        case 'return': {
          this.consume();
          let arg = null;
          if (!this.atPunc(';') && !this.atPunc('}') && !this.atPunc(')') && !this.atType('eof')) arg = this.parseExpression();
          if (this.atPunc(';') || this.atPunc('}') || this.atPunc(')') || this.atType('eof')) this.semi();
          return { type: 'Return', arg };
        }
        case 'throw': {
          this.consume();
          const arg = this.parseExpression();
          this.semi();
          return { type: 'Throw', arg };
        }
        case 'break': {
          this.consume();
          let label = null;
          if (this.atType('ident') && !this.atPunc(';')) label = this.consume().value;
          this.semi();
          return { type: 'Break', label };
        }
        case 'continue': {
          this.consume();
          let label = null;
          if (this.atType('ident') && !this.atPunc(';')) label = this.consume().value;
          this.semi();
          return { type: 'Continue', label };
        }
        case 'import': {
          const line = this.peek().line;
          while (!this.atPunc(';') && !this.atType('eof')) this.consume();
          this.semi();
          return { type: 'Import', line };
        }
        case 'export': {
          this.consume();
          if (this.atPunc('{') || this.atPunc('*')) {
            while (!this.atPunc(';') && !this.atType('eof')) this.consume();
            this.semi();
            return { type: 'Empty' };
          }
          if (this.atPunc('default')) {
            this.consume();
            return this.parseStatement();
          }
          return this.parseStatement();
        }
        default:
          break;
      }
    }
    if (t.type === 'ident' && t.contextual) {
      const word = t.value;
      if (word === 'interface' || word === 'type') {
        if (word === 'interface') {
          this.consume();
          this.ident();
          if (this.atPunc('<')) this.skipTypeArgs();
          if (this.at('extends')) {
            this.consume();
            this.parseType();
          }
          if (this.atPunc('{')) this.skipBalancedBraces();
          return { type: 'Empty' };
        }
        this.consume();
        this.ident();
        if (this.atPunc('<')) this.skipTypeArgs();
        if (this.eat('=')) this.parseType();
        this.semi();
        return { type: 'Empty' };
      }
      if (word === 'enum') return this.parseEnumDecl();
      if (word === 'abstract') {
        this.consume();
        if (this.at('class')) return this.parseClassDecl();
        if (this.atType('ident')) {
          this.consume();
          return this.parseStatement();
        }
      }
      if (word === 'defer') {
        this.consume();
        if (this.atPunc('{')) return { type: 'Defer', body: this.parseBlock() };
        return { type: 'Defer', body: { type: 'Block', body: [this.parseStatement()] } };
      }
      if (word === 'declare') {
        while (!this.atPunc(';') && !this.atType('eof')) this.consume();
        this.semi();
        return { type: 'Empty' };
      }
    }
    if (t.type === 'ident' && this.atPunc(':', 1)) {
      const label = this.consume().value;
      this.consume();
      const body = this.parseStatement();
      return { type: 'Labeled', label, body };
    }
    const expr = this.parseExpression();
    this.semi();
    return { type: 'ExprStmt', expr };
  }

  parseVarDecl() {
    const kind = this.consume().value;
    const decls = [];
    do {
      const pattern = this.parsePattern();
      let typeAnnotation = null;
      if (this.eat(':')) typeAnnotation = this.parseType();
      let init = null;
      if (this.eat('=')) init = this.parseAssignment();
      decls.push({ pattern, init, typeAnnotation });
    } while (this.eat(','));
    this.semi();
    return { type: 'VarDecl', kind, decls };
  }

  parseFnDecl(flags) {
    this.expect('fn');
    let generator = !!this.eat('*');
    let name;
    if (this.atType('ident') || (this.atType('kw') && !this.atPunc('('))) {
      name = this.ident();
    } else {
      name = null;
    }
    if (this.atPunc('<')) this.skipTypeArgs();
    const params = this.parseParams();
    if (this.eat(':')) this.parseType();
    const body = this.parseBlock();
    return {
      type: 'FnDecl',
      name,
      params,
      body,
      isAsync: !!flags.isAsync,
      isGenerator: !!flags.isGenerator || generator,
    };
  }

  parseClassDecl() {
    this.expect('class');
    const name = this.ident();
    if (this.atPunc('<')) this.skipTypeArgs();
    let superClass = null;
    if (this.at('extends')) {
      this.consume();
      superClass = this.parseExpressionNoCall();
      if (this.atPunc('<')) this.skipTypeArgs();
    }
    if (this.at('implements')) {
      this.consume();
      this.parseType();
      while (this.eat(',')) this.parseType();
    }
    this.expectPunc('{');
    const members = [];
    while (!this.atPunc('}') && !this.atType('eof')) {
      if (this.eat(';')) continue;
      let isStatic = false;
      let kind = 'method';
      let isAsync = false;
      let isGenerator = false;
      for (;;) {
        if (this.at('static')) {
          this.consume();
          isStatic = true;
          continue;
        }
        if (this.at('private') || this.at('protected') || this.at('public') || this.at('readonly') || this.at('abstract')) {
          this.consume();
          continue;
        }
        if (this.atType('kw') && this.at('async')) {
          this.consume();
          isAsync = true;
          continue;
        }
        if (this.atPunc('*')) {
          this.consume();
          isGenerator = true;
          continue;
        }
        if (this.atPunc('<')) {
          this.skipTypeArgs();
          continue;
        }
        break;
      }
      let getSet = null;
      if ((this.at('get') || this.at('set')) && this.atType('ident', 1) && this.atPunc('(', 2)) {
        getSet = this.consume().value;
      }
      const memberNameTok = this.consume();
      if (!memberNameTok) this.error('Unexpected end of class');
      const memberName = memberNameTok.value;
      if (this.atPunc('<')) this.skipTypeArgs();
      if (this.atPunc('(')) {
        const params = this.parseParams();
        if (this.eat(':')) this.parseType();
        let body = null;
        if (this.atPunc('{')) body = this.parseBlock();
        else this.semi();
        const memberKind = memberName === 'constructor' ? 'constructor' : getSet || 'method';
        members.push({
          kind: memberKind,
          name: memberName,
          params,
          body,
          isStatic,
          isAsync,
          isGenerator,
        });
      } else {
        this.eat('?');
        let typeAnnotation = null;
        if (this.eat(':')) typeAnnotation = this.parseType();
        let init = null;
        if (this.eat('=')) init = this.parseAssignment();
        this.semi();
        members.push({ kind: 'field', name: memberName, init, isStatic, typeAnnotation });
      }
    }
    this.expectPunc('}');
    return { type: 'ClassDecl', name, superClass, members };
  }

  parseEnumDecl() {
    this.consume();
    const name = this.ident();
    this.expectPunc('{');
    const members = [];
    let next = 0;
    while (!this.atPunc('}') && !this.atType('eof')) {
      const memberName = this.ident();
      let value = next;
      if (this.eat('=')) {
        const init = this.parseAssignment();
        if (init.type === 'Literal' && typeof init.value === 'number') value = init.value;
        else if (init.type === 'Literal' && typeof init.value === 'string') value = init.value;
        else value = next;
      }
      if (typeof value === 'number') next = value + 1;
      members.push({ name: memberName, value });
      if (!this.eat(',')) break;
    }
    this.expectPunc('}');
    return { type: 'EnumDecl', name, members };
  }

  parseIf() {
    this.consume();
    this.expectPunc('(');
    const test = this.parseExpression();
    this.expectPunc(')');
    const consequent = this.atPunc(';') ? (this.consume(), { type: 'Block', body: [] }) : this.parseStatement();
    let alternate = null;
    if (this.at('else')) {
      this.consume();
      alternate = this.parseStatement();
    }
    return { type: 'If', test, consequent, alternate };
  }

  parseWhile() {
    this.consume();
    this.expectPunc('(');
    const test = this.parseExpression();
    this.expectPunc(')');
    const body = this.parseStatement();
    return { type: 'While', test, body };
  }

  parseDoWhile() {
    this.consume();
    const body = this.parseStatement();
    this.expect('while');
    this.expectPunc('(');
    const test = this.parseExpression();
    this.expectPunc(')');
    this.semi();
    return { type: 'DoWhile', body, test };
  }

  parseFor() {
    this.consume();
    let isAwait = false;
    if (this.at('await')) {
      this.consume();
      isAwait = true;
    }
    this.expectPunc('(');
    const saved = this.pos;
    if (this.at('let') || this.at('const')) {
      const declKind = this.consume().value;
      try {
        const pattern = this.parsePattern();
        let typeAnnotation = null;
        if (this.eat(':')) typeAnnotation = this.parseType();
        if (this.at('of') || this.at('in')) {
          const mode = this.consume().value;
          const iterable = this.parseExpression();
          this.expectPunc(')');
          const body = this.parseStatement();
          return { type: 'ForOf', mode, declKind, pattern, iterable, body, isAwait, typeAnnotation };
        }
      } catch {
        // fall through to a classic for loop
      }
      this.pos = saved;
    }
    let init = null;
    if (!this.atPunc(';')) {
      if (this.at('let') || this.at('const')) init = this.parseVarDecl();
      else {
        init = this.parseExpression();
        this.expectPunc(';');
      }
    } else {
      this.consume();
    }
    let test = null;
    if (!this.atPunc(';')) test = this.parseExpression();
    this.expectPunc(';');
    let update = null;
    if (!this.atPunc(')')) update = this.parseExpression();
    this.expectPunc(')');
    const body = this.parseStatement();
    return { type: 'For', init, test, update, body };
  }

  parseSwitch() {
    this.consume();
    this.expectPunc('(');
    const discriminant = this.parseExpression();
    this.expectPunc(')');
    this.expectPunc('{');
    const cases = [];
    while (!this.atPunc('}') && !this.atType('eof')) {
      let test = null;
      if (this.at('case')) {
        this.consume();
        test = this.parseExpression();
        this.expectPunc(':');
      } else if (this.at('default')) {
        this.consume();
        this.expectPunc(':');
      } else {
        this.error('Expected case or default in switch');
      }
      const consequent = [];
      while (!this.atPunc('}') && !this.at('case') && !this.at('default') && !this.atType('eof')) {
        if (this.eat(';')) continue;
        consequent.push(this.parseStatement());
      }
      cases.push({ test, consequent });
    }
    this.expectPunc('}');
    return { type: 'Switch', discriminant, cases };
  }

  parseTry() {
    this.consume();
    const block = this.parseBlock();
    let handler = null;
    if (this.at('catch')) {
      this.consume();
      let param = null;
      if (this.eat('(')) {
        param = this.parsePattern();
        if (this.eat(':')) this.parseType();
        this.expectPunc(')');
      }
      const body = this.parseBlock();
      handler = { param, body };
    }
    let finalizer = null;
    if (this.at('finally')) {
      this.consume();
      finalizer = this.parseBlock();
    }
    return { type: 'Try', block, handler, finalizer };
  }

  // ---- expressions ------------------------------------------------------

  parseExpression() {
    return this.parseAssignment();
  }

  tryParseArrow() {
    const saved = this.pos;
    let isAsync = false;
    if (this.at('async') && (this.atPunc('(', 1) || this.atType('ident', 1) || this.atPunc('<', 1))) {
      this.consume();
      isAsync = true;
    }
    try {
      let params = null;
      if (this.atType('ident') && this.atPunc('=>', 1)) {
        const name = this.consume().value;
        params = [{ pattern: { type: 'IdentPattern', name }, rest: false, optional: false, def: null }];
      } else {
        if (this.atPunc('<')) this.skipTypeArgs();
        if (!this.atPunc('(')) {
          this.pos = saved;
          return null;
        }
        params = this.parseParams();
        if (this.eat(':')) this.parseType();
        if (!this.atPunc('=>')) {
          this.pos = saved;
          return null;
        }
      }
      this.expectPunc('=>');
      let body;
      if (this.atPunc('{')) body = this.parseBlock();
      else body = this.parseAssignment();
      return { type: 'Arrow', params, body, isAsync };
    } catch {
      this.pos = saved;
      return null;
    }
  }

  parseAssignment() {
    const arrow = this.tryParseArrow();
    if (arrow) return arrow;
    const left = this.parseConditional();
    const t = this.peek();
    if (t && t.type === 'punc' && ASSIGN_OPS.has(t.value)) {
      this.consume();
      const right = this.parseAssignment();
      return { type: 'Assign', op: t.value, left, right };
    }
    return left;
  }

  parseConditional() {
    const test = this.parseNullish();
    if (this.eat('?')) {
      const consequent = this.parseAssignment();
      this.expectPunc(':');
      const alternate = this.parseAssignment();
      return { type: 'Conditional', test, consequent, alternate };
    }
    return test;
  }

  parseBinaryLevel(ops, next) {
    let left = next.call(this);
    for (;;) {
      const t = this.peek();
      if (!t) break;
      if (t.type === 'punc' && ops.includes(t.value)) {
        this.consume();
        const right = next.call(this);
        left = { type: 'Binary', op: t.value, left, right };
      } else if ((t.type === 'kw' || (t.type === 'ident' && t.contextual)) && ops.includes(t.value)) {
        this.consume();
        const right = t.value === 'is' ? this.parseIsType() : next.call(this);
        left = { type: 'Binary', op: t.value, left, right };
      } else {
        break;
      }
    }
    return left;
  }

  parseIsType() {
    if (this.atPunc('<')) this.skipTypeArgs();
    const name = this.ident();
    return { type: 'Ident', name };
  }

  parseNullish() {
    return this.parseBinaryLevel(['??'], this.parseLogicalOr);
  }

  parseLogicalOr() {
    return this.parseBinaryLevel(['||'], this.parseLogicalAnd);
  }

  parseLogicalAnd() {
    return this.parseBinaryLevel(['&&'], this.parseBitwiseOr);
  }

  parseBitwiseOr() {
    return this.parseBinaryLevel(['|'], this.parseBitwiseXor);
  }

  parseBitwiseXor() {
    return this.parseBinaryLevel(['^'], this.parseBitwiseAnd);
  }

  parseBitwiseAnd() {
    return this.parseBinaryLevel(['&'], this.parseEquality);
  }

  parseEquality() {
    return this.parseBinaryLevel(['==', '!=', '===', '!=='], this.parseRelational);
  }

  parseRelational() {
    let left = this.parseBinaryLevel(
      ['<', '<=', '>', '>=', 'in', 'is'],
      function () {
        return this.parseShift();
      },
    );
    while (this.at('as')) {
      this.consume();
      this.parseType();
      left = { type: 'As', expr: left };
    }
    return left;
  }

  parseShift() {
    return this.parseBinaryLevel(['<<', '>>', '>>>'], this.parseAdditive);
  }

  parseAdditive() {
    return this.parseBinaryLevel(['+', '-'], this.parseMultiplicative);
  }

  parseMultiplicative() {
    return this.parseBinaryLevel(['*', '/', '%'], this.parseExponent);
  }

  parseExponent() {
    const left = this.parseUnary();
    if (this.atPunc('**')) {
      this.consume();
      return { type: 'Binary', op: '**', left, right: this.parseExponent() };
    }
    return left;
  }

  parseUnary() {
    const t = this.peek();
    if (!t) this.error('Unexpected end of expression');
    if (t.type === 'punc' && ['!', '-', '+', '~'].includes(t.value)) {
      this.consume();
      return { type: 'Unary', op: t.value, arg: this.parseUnary() };
    }
    if (t.type === 'punc' && (t.value === '++' || t.value === '--')) {
      this.consume();
      return { type: 'Update', op: t.value, prefix: true, arg: this.parseUnary() };
    }
    if (t.type === 'kw' && t.value === 'await') {
      this.consume();
      const arg = this.parseUnary();
      return { type: 'Await', arg };
    }
    if (t.type === 'kw' && t.value === 'yield') {
      this.consume();
      if (this.atPunc('*')) {
        this.consume();
        return { type: 'Yield', arg: this.parseUnary(), delegate: true };
      }
      if (this.atPunc(';') || this.atPunc('}') || this.atPunc(')') || this.atPunc(',')) {
        return { type: 'Yield', arg: null, delegate: false };
      }
      return { type: 'Yield', arg: this.parseAssignment(), delegate: false };
    }
    if ((t.type === 'ident' || t.type === 'kw') && t.value === 'delete') {
      this.consume();
      return { type: 'Unary', op: 'delete', arg: this.parseUnary() };
    }
    if ((t.type === 'ident' || t.type === 'kw') && t.value === 'typeof') {
      this.consume();
      return { type: 'Unary', op: 'typeof', arg: this.parseUnary() };
    }
    if ((t.type === 'ident' || t.type === 'kw') && t.value === 'kind') {
      // `kind x` is Tandem's typeof; `kind` is contextual, so only treat it as
      // an operator when an expression follows.
      const next = this.peek(1);
      if (next && (next.type === 'ident' || next.type === 'str' || next.type === 'num' || next.type === 'kw' || (next.type === 'punc' && (next.value === '(' || next.value === '[')))) {
        this.consume();
        return { type: 'KindOf', arg: this.parseUnary() };
      }
    }
    return this.parsePostfix();
  }

  parsePostfix() {
    let expr = this.parsePrimary();
    for (;;) {
      if (this.atPunc('.')) {
        this.consume();
        const name = this.ident();
        expr = { type: 'Member', object: expr, property: { type: 'Literal', value: name }, computed: false, optional: false };
      } else if (this.atPunc('?.')) {
        this.consume();
        if (this.atPunc('[')) {
          this.consume();
          const prop = this.parseExpression();
          this.expectPunc(']');
          expr = { type: 'Member', object: expr, property: prop, computed: true, optional: true };
        } else if (this.atPunc('(')) {
          const args = this.parseArguments();
          expr = { type: 'Call', callee: expr, args, optional: true };
        } else {
          const name = this.ident();
          expr = { type: 'Member', object: expr, property: { type: 'Literal', value: name }, computed: false, optional: true };
        }
      } else if (this.atPunc('[')) {
        this.consume();
        const prop = this.parseExpression();
        this.expectPunc(']');
        expr = { type: 'Member', object: expr, property: prop, computed: true, optional: false };
      } else if (this.atPunc('(')) {
        const args = this.parseArguments();
        expr = { type: 'Call', callee: expr, args, optional: false };
      } else if (this.atPunc('++') || this.atPunc('--')) {
        const op = this.consume().value;
        expr = { type: 'Update', op, prefix: false, arg: expr };
      } else {
        break;
      }
    }
    return expr;
  }

  parseArguments() {
    this.expectPunc('(');
    const positional = [];
    const named = [];
    while (!this.atPunc(')') && !this.atType('eof')) {
      if (this.atPunc('...')) {
        this.consume();
        positional.push({ spread: true, expr: this.parseAssignment() });
      } else if ((this.atType('ident') || this.atType('kw')) && this.atPunc(':', 1)) {
        const name = this.consume().value;
        this.consume();
        named.push({ name, value: this.parseAssignment() });
      } else {
        positional.push({ spread: false, expr: this.parseAssignment() });
      }
      if (!this.eat(',')) break;
    }
    this.expectPunc(')');
    return { positional, named };
  }

  parsePrimary() {
    const t = this.peek();
    if (!t) this.error('Unexpected end of expression');
    if (t.type === 'num') {
      this.consume();
      return { type: 'Literal', value: t.value };
    }
    if (t.type === 'str') {
      this.consume();
      return { type: 'Literal', value: t.value };
    }
    if (t.type === 'tpl') {
      this.consume();
      const exprs = t.exprs.map((tokens) => new Parser(tokens).parseExpression());
      return { type: 'Template', strings: t.strings, exprs };
    }
    if (t.type === 'regex') {
      this.consume();
      return { type: 'Regex', pattern: t.pattern, flags: t.flags };
    }
    if (t.type === 'kw') {
      switch (t.value) {
        case 'true':
          this.consume();
          return { type: 'Literal', value: true };
        case 'false':
          this.consume();
          return { type: 'Literal', value: false };
        case 'null':
          this.consume();
          return { type: 'Literal', value: null };
        case 'undefined':
          this.consume();
          return { type: 'Literal', value: undefined };
        case 'new':
          return this.parseNew();
        case 'super':
          this.consume();
          if (this.atPunc('(')) {
            const args = this.parseArguments();
            return { type: 'SuperCall', args };
          }
          return { type: 'Super' };
        case 'fn':
          return this.parseFnExpression();
        case 'async':
          if (this.at('fn', 1)) {
            this.consume();
            return this.parseFnExpression({ isAsync: true });
          }
          if (this.atPunc('(', 1) || this.atType('ident', 1)) {
            const arrow = this.tryParseArrow();
            if (arrow) return arrow;
          }
          break;
        default:
          this.error(`Unexpected keyword '${t.value}'`);
      }
    }
    if (t.type === 'ident') {
      if (this.atPunc('(', 1) || this.atPunc('.', 1) || this.atPunc('[', 1) || this.atPunc('?.', 1)) {
        // plain identifier or a call/member chain
      }
      this.consume();
      return { type: 'Ident', name: t.value };
    }
    if (t.type === 'punc') {
      if (t.value === '(') {
        this.consume();
        const expr = this.parseExpression();
        this.eat(',');
        this.expectPunc(')');
        return expr;
      }
      if (t.value === '[') return this.parseArrayLiteral();
      if (t.value === '{') return this.parseObjectLiteral();
      if (t.value === '<') {
        // generic arrow that tryParseArrow did not claim: skip type parameters
        this.skipTypeArgs();
        return this.parsePrimary();
      }
    }
    this.error(`Unexpected token '${t.value}'`);
  }

  parseFnExpression(flags = {}) {
    this.expect('fn');
    let isGenerator = !!this.eat('*');
    let name = null;
    if (this.atType('ident')) name = this.consume().value;
    if (this.atPunc('<')) this.skipTypeArgs();
    const params = this.parseParams();
    if (this.eat(':')) this.parseType();
    const body = this.parseBlock();
    return { type: 'FunctionExpr', name, params, body, isAsync: !!flags.isAsync, isGenerator };
  }

  parseNew() {
    this.consume();
    let callee;
    if (this.at('new')) callee = this.parseNew();
    else {
      const name = this.ident();
      callee = { type: 'Ident', name };
      while (this.atPunc('.')) {
        this.consume();
        callee = { type: 'Member', object: callee, property: { type: 'Literal', value: this.ident() }, computed: false };
      }
    }
    if (this.atPunc('<')) {
      const saved = this.pos;
      try {
        this.skipTypeArgs();
        if (!this.atPunc('(')) {
          this.pos = saved;
        }
      } catch {
        this.pos = saved;
      }
    }
    let args = { positional: [], named: [] };
    if (this.atPunc('(')) args = this.parseArguments();
    return { type: 'New', callee, args };
  }

  parseExpressionNoCall() {
    const name = this.ident();
    return { type: 'Ident', name };
  }

  parseArrayLiteral() {
    this.expectPunc('[');
    const elements = [];
    while (!this.atPunc(']') && !this.atType('eof')) {
      if (this.atPunc(',')) {
        this.consume();
        elements.push(null);
        continue;
      }
      if (this.atPunc('...')) {
        this.consume();
        elements.push({ spread: true, expr: this.parseAssignment() });
      } else {
        elements.push({ spread: false, expr: this.parseAssignment() });
      }
      if (!this.eat(',')) break;
    }
    this.expectPunc(']');
    return { type: 'ArrayLiteral', elements };
  }

  parseObjectLiteral() {
    this.expectPunc('{');
    const props = [];
    while (!this.atPunc('}') && !this.atType('eof')) {
      if (this.atPunc('...')) {
        this.consume();
        props.push({ kind: 'spread', value: this.parseAssignment() });
        if (!this.eat(',')) break;
        continue;
      }
      let key;
      let computed = false;
      let keyNode;
      if (this.atPunc('[')) {
        this.consume();
        keyNode = this.parseExpression();
        this.expectPunc(']');
        computed = true;
        key = null;
      } else {
        const kt = this.consume();
        if (!kt) this.error('Unexpected end of object literal');
        key = kt.type === 'ident' || kt.type === 'kw' || kt.type === 'str' || kt.type === 'num' ? String(kt.type === 'str' ? kt.value : kt.value) : kt.value;
        keyNode = { type: 'Literal', value: key };
      }
      if (this.atPunc('(')) {
        const params = this.parseParams();
        if (this.eat(':')) this.parseType();
        const body = this.parseBlock();
        props.push({ kind: 'prop', key, computed, keyNode, value: { type: 'FunctionExpr', params, body, isMethod: true } });
      } else if (this.eat(':')) {
        const value = this.parseAssignment();
        props.push({ kind: 'prop', key, computed, keyNode, value });
      } else if (this.atPunc('=')) {
        // `{ x = 1 }` default-in-destructuring form appears only in patterns.
        this.consume();
        const value = this.parseAssignment();
        props.push({ kind: 'prop', key, computed, keyNode, value });
      } else {
        props.push({ kind: 'prop', key, computed, keyNode, value: { type: 'Ident', name: key } });
      }
      if (!this.eat(',')) break;
    }
    this.expectPunc('}');
    return { type: 'ObjectLiteral', props };
  }
}
