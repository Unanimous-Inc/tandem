// Tandem lexer for the browser playground. Produces a flat token stream;
// template literals carry their interpolation token arrays recursively.

export class TandemSyntaxError extends Error {
  constructor(message, line = 0, col = 0) {
    super(line ? `${message} (line ${line}, column ${col})` : message);
    this.name = 'SyntaxError';
    this.tandemLine = line;
    this.tandemCol = col;
  }
}

export const KEYWORDS = new Set([
  'async', 'await', 'break', 'case', 'catch', 'class', 'const', 'continue',
  'do', 'else', 'export', 'false', 'finally', 'fn', 'for', 'if', 'import',
  'in', 'let', 'new', 'null', 'of', 'return', 'super', 'switch', 'throw',
  'true', 'try', 'undefined', 'while', 'yield',
]);

const CONTEXTUAL = new Set([
  'as', 'abstract', 'defer', 'delete', 'enum', 'extends', 'from', 'get', 'implements',
  'interface', 'is', 'kind', 'private', 'protected', 'public', 'readonly', 'set',
  'static', 'type', 'typeof',
]);

const OPERATORS = [
  '>>>=', '===', '!==', '>>>', '**=', '<<=', '>>=', '...', '&&=', '||=', '??=',
  '=>', '==', '!=', '<=', '>=', '&&', '||', '??', '?.', '++', '--', '+=', '-=',
  '*=', '/=', '%=', '&=', '|=', '^=', '<<', '>>', '**',
];

const ID_START = /[A-Za-z_$\p{L}]/u;
const ID_PART = /[A-Za-z0-9_$\p{L}\p{N}]/u;

function isDigit(c) {
  return c >= '0' && c <= '9';
}

export function tokenize(src) {
  return new Lexer(src).run();
}

class Lexer {
  constructor(src) {
    this.src = src;
    this.i = 0;
    this.line = 1;
    this.col = 1;
    this.tokens = [];
  }

  peek(offset = 0) {
    return this.src[this.i + offset];
  }

  advance() {
    const c = this.src[this.i++];
    if (c === '\n') {
      this.line++;
      this.col = 1;
    } else if (c !== undefined) {
      this.col++;
    }
    return c;
  }

  push(tok) {
    tok.line = tok.line ?? this.line;
    tok.col = tok.col ?? this.col;
    this.tokens.push(tok);
  }

  error(message, line = this.line, col = this.col) {
    throw new TandemSyntaxError(message, line, col);
  }

  run() {
    // A shebang-like attribute (`#![no_std]`) is accepted and skipped.
    if (this.src.startsWith('#!')) {
      while (this.i < this.src.length && this.advance() !== '\n') { /* skip */ }
    }
    while (this.i < this.src.length) {
      const c = this.peek();
      if (c === ' ' || c === '\t' || c === '\r' || c === '\n') {
        this.advance();
        continue;
      }
      if (c === '/' && this.peek(1) === '/') {
        while (this.i < this.src.length && this.peek() !== '\n') this.advance();
        continue;
      }
      if (c === '/' && this.peek(1) === '*') {
        const line = this.line;
        const col = this.col;
        this.advance();
        this.advance();
        let closed = false;
        while (this.i < this.src.length) {
          if (this.peek() === '*' && this.peek(1) === '/') {
            this.advance();
            this.advance();
            closed = true;
            break;
          }
          this.advance();
        }
        if (!closed) this.error('Unterminated block comment', line, col);
        continue;
      }
      if (c === '"' || c === "'") {
        this.readString(c);
        continue;
      }
      if (c === '`') {
        this.readTemplate();
        continue;
      }
      if (isDigit(c) || (c === '.' && isDigit(this.peek(1)))) {
        this.readNumber();
        continue;
      }
      if (ID_START.test(c)) {
        this.readIdent();
        continue;
      }
      if (c === '/' && this.canStartRegex()) {
        this.readRegex();
        continue;
      }
      this.readOperator();
    }
    this.push({ type: 'eof', value: '', line: this.line, col: this.col });
    return this.tokens;
  }

  canStartRegex() {
    const prev = this.tokens[this.tokens.length - 1];
    if (!prev) return true;
    if (prev.type === 'num' || prev.type === 'str' || prev.type === 'tpl' || prev.type === 'ident' || prev.type === 'regex') return false;
    if (prev.type === 'kw') return !['true', 'false', 'null', 'undefined', 'super'].includes(prev.value);
    if (prev.type === 'punc') {
      return !(prev.value === ')' || prev.value === ']' || prev.value === '}' || prev.value === '++' || prev.value === '--');
    }
    return true;
  }

  readIdent() {
    const start = this.i;
    const line = this.line;
    const col = this.col;
    while (this.i < this.src.length && ID_PART.test(this.peek())) this.advance();
    const value = this.src.slice(start, this.i);
    if (KEYWORDS.has(value)) this.push({ type: 'kw', value, line, col });
    else this.push({ type: 'ident', value, line, col, contextual: CONTEXTUAL.has(value) });
  }

  readNumber() {
    const line = this.line;
    const col = this.col;
    const start = this.i;
    let text = '';
    if (this.peek() === '0' && /[xXbBoO]/.test(this.peek(1) || '')) {
      this.advance();
      text += '0';
      const radix = this.advance();
      text += radix;
      while (this.i < this.src.length && /[0-9a-fA-F_]/.test(this.peek())) {
        const c = this.advance();
        if (c !== '_') text += c;
      }
    } else {
      while (this.i < this.src.length && (isDigit(this.peek()) || this.peek() === '_')) {
        const c = this.advance();
        if (c !== '_') text += c;
      }
      if (this.peek() === '.' && isDigit(this.peek(1))) {
        text += this.advance();
        while (this.i < this.src.length && (isDigit(this.peek()) || this.peek() === '_')) {
          const c = this.advance();
          if (c !== '_') text += c;
        }
      }
      if (this.peek() === 'e' || this.peek() === 'E') {
        const next = this.peek(1) || '';
        const next2 = this.peek(2) || '';
        if (isDigit(next) || ((next === '+' || next === '-') && isDigit(next2))) {
          text += this.advance();
          if (this.peek() === '+' || this.peek() === '-') text += this.advance();
          while (this.i < this.src.length && (isDigit(this.peek()) || this.peek() === '_')) {
            const c = this.advance();
            if (c !== '_') text += c;
          }
        }
      }
    }
    // An integer suffix (`i64`, `u8`, `f64`) is accepted and typed away.
    const suffix = /^(?:[iu](?:8|16|32|64)|f64)/.exec(this.src.slice(this.i));
    if (suffix) {
      for (let k = 0; k < suffix[0].length; k++) this.advance();
    }
    let value;
    if (/^0[xX]/.test(text)) value = parseInt(text.slice(2).replace(/_/g, ''), 16);
    else if (/^0[bB]/.test(text)) value = parseInt(text.slice(2).replace(/_/g, ''), 2);
    else if (/^0[oO]/.test(text)) value = parseInt(text.slice(2).replace(/_/g, ''), 8);
    else value = Number(text.replace(/_/g, ''));
    if (Number.isNaN(value) && text !== 'NaN') this.error(`invalid number literal '${this.src.slice(start, this.i)}'`, line, col);
    this.push({ type: 'num', value, raw: text, line, col });
  }

  readEscapeInString(quote) {
    const c = this.advance();
    if (c === undefined) this.error('Unterminated escape');
    switch (c) {
      case 'n': return '\n';
      case 't': return '\t';
      case 'r': return '\r';
      case '0': return '\0';
      case 'e': return '\x1b';
      case '\\': return '\\';
      case "'": return "'";
      case '"': return '"';
      case '`': return '`';
      case '$': return '$';
      case 'x': {
        const hex = this.src.slice(this.i, this.i + 2);
        if (!/^[0-9a-fA-F]{2}$/.test(hex)) this.error('Invalid \\x escape');
        this.advance();
        this.advance();
        return String.fromCharCode(parseInt(hex, 16));
      }
      case 'u': {
        if (this.peek() === '{') {
          this.advance();
          let hex = '';
          while (this.i < this.src.length && this.peek() !== '}') hex += this.advance();
          if (this.peek() === '}') this.advance();
          const cp = parseInt(hex, 16);
          if (!Number.isFinite(cp)) this.error('Invalid \\u{...} escape');
          return String.fromCodePoint(cp);
        }
        const hex = this.src.slice(this.i, this.i + 4);
        if (!/^[0-9a-fA-F]{4}$/.test(hex)) this.error('Invalid \\u escape');
        for (let k = 0; k < 4; k++) this.advance();
        return String.fromCharCode(parseInt(hex, 16));
      }
      default:
        return c;
    }
  }

  readString(quote) {
    const line = this.line;
    const col = this.col;
    this.advance();
    let out = '';
    while (this.i < this.src.length) {
      const c = this.peek();
      if (c === quote) {
        this.advance();
        this.push({ type: 'str', value: out, quote, line, col });
        return;
      }
      if (c === '\n') {
        this.error('Unterminated string literal', line, col);
      }
      if (c === '\\') {
        this.advance();
        out += this.readEscapeInString(quote);
        continue;
      }
      out += this.advance();
    }
    this.error('Unterminated string literal', line, col);
  }

  // Reads the source text inside `${ ... }` up to the matching close brace,
  // respecting nested strings, templates and comments.
  readInterpolationExpression() {
    const line = this.line;
    const col = this.col;
    let depth = 1;
    let out = '';
    while (this.i < this.src.length) {
      const c = this.peek();
      if (c === '"' || c === "'") {
        const q = this.advance();
        out += q;
        while (this.i < this.src.length) {
          const d = this.advance();
          out += d;
          if (d === '\\') {
            out += this.advance();
            continue;
          }
          if (d === q) break;
        }
        continue;
      }
      if (c === '`') {
        // A nested template: copy it whole, including its own interpolations.
        let tDepth = 0;
        out += this.advance();
        while (this.i < this.src.length) {
          const d = this.advance();
          out += d;
          if (d === '\\') {
            out += this.advance();
            continue;
          }
          if (d === '`' && tDepth === 0) break;
          if (d === '$' && this.peek() === '{') {
            tDepth++;
            out += this.advance();
          } else if (d === '}' && tDepth > 0) {
            tDepth--;
          }
        }
        continue;
      }
      if (c === '/' && this.peek(1) === '/') {
        while (this.i < this.src.length && this.peek() !== '\n') out += this.advance();
        continue;
      }
      if (c === '/' && this.peek(1) === '*') {
        out += this.advance();
        out += this.advance();
        while (this.i < this.src.length) {
          if (this.peek() === '*' && this.peek(1) === '/') {
            out += this.advance();
            out += this.advance();
            break;
          }
          out += this.advance();
        }
        continue;
      }
      if (c === '{') {
        depth++;
        out += this.advance();
        continue;
      }
      if (c === '}') {
        depth--;
        if (depth === 0) {
          this.advance();
          return { text: out, line, col };
        }
        out += this.advance();
        continue;
      }
      out += this.advance();
    }
    this.error('Unterminated template interpolation', line, col);
  }

  readTemplate() {
    const line = this.line;
    const col = this.col;
    this.advance();
    const strings = [];
    const exprs = [];
    let chunk = '';
    while (this.i < this.src.length) {
      const c = this.peek();
      if (c === '`') {
        this.advance();
        strings.push(chunk);
        this.push({ type: 'tpl', strings, exprs, line, col });
        return;
      }
      if (c === '\\') {
        this.advance();
        chunk += this.readEscapeInString('`');
        continue;
      }
      if (c === '$' && this.peek(1) === '{') {
        this.advance();
        this.advance();
        strings.push(chunk);
        chunk = '';
        const { text, line: eline, col: ecol } = this.readInterpolationExpression();
        const inner = new Lexer(text);
        inner.line = eline;
        inner.col = ecol;
        exprs.push(inner.run());
        continue;
      }
      chunk += this.advance();
    }
    this.error('Unterminated template literal', line, col);
  }

  readRegex() {
    const line = this.line;
    const col = this.col;
    this.advance();
    let pattern = '';
    let inClass = false;
    while (this.i < this.src.length) {
      const c = this.peek();
      if (c === '\n') this.error('Unterminated regular expression', line, col);
      if (c === '\\') {
        pattern += this.advance();
        if (this.i < this.src.length) pattern += this.advance();
        continue;
      }
      if (c === '[') inClass = true;
      else if (c === ']') inClass = false;
      if (c === '/' && !inClass) {
        this.advance();
        break;
      }
      pattern += this.advance();
    }
    let flags = '';
    while (this.i < this.src.length && /[a-z]/i.test(this.peek())) flags += this.advance();
    this.push({ type: 'regex', pattern, flags, line, col });
  }

  readOperator() {
    const line = this.line;
    const col = this.col;
    const three = this.src.slice(this.i, this.i + 4);
    for (const op of OPERATORS) {
      if (this.src.startsWith(op, this.i)) {
        for (let k = 0; k < op.length; k++) this.advance();
        this.push({ type: 'punc', value: op, line, col });
        return;
      }
    }
    const c = this.advance();
    if ('()[]{};,:?.+-*/%<>=!&|^~'.includes(c)) {
      this.push({ type: 'punc', value: c, line, col });
      return;
    }
    this.error(`Unexpected character '${c}'`, line, col);
  }
}
