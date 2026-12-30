// A compact TOON (Token-Oriented Object Notation) codec for the playground.
// It covers the canonical encodings the runtime emits: tabular arrays of
// uniform objects, nested field groups, keyed tabular objects, inline
// primitive arrays, list form for mixed arrays, quoted strings and keys.

const MAX_DEPTH = 64;

function isPrimitive(v) {
  return v === null || typeof v === 'number' || typeof v === 'string' || typeof v === 'boolean';
}

function isObject(v) {
  return v !== null && typeof v === 'object' && !Array.isArray(v);
}

function numericLike(s) {
  return /^[+-]?[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?$/.test(s);
}

function needsQuote(s, delim, root = false) {
  if (s.length === 0) return true;
  if (s[0] === ' ' || s[0] === '\t' || s[s.length - 1] === ' ' || s[s.length - 1] === '\t') return true;
  if (s === 'true' || s === 'false' || s === 'null') return true;
  if (numericLike(s)) return true;
  if (s[0] === '-' || s[0] === '#') return true;
  if (root && s.startsWith('\uFEFF')) return true;
  for (const ch of s) {
    const code = ch.charCodeAt(0);
    if (code < 0x20) return true;
    if (ch === ':' || ch === '"' || ch === '\\') return true;
    if (ch === '[' || ch === ']' || ch === '{' || ch === '}') return true;
    if (delim && ch === delim) return true;
  }
  return false;
}

function escapeString(s) {
  let out = '';
  for (const ch of s) {
    const code = ch.charCodeAt(0);
    if (ch === '\\') out += '\\\\';
    else if (ch === '"') out += '\\"';
    else if (ch === '\n') out += '\\n';
    else if (ch === '\r') out += '\\r';
    else if (ch === '\t') out += '\\t';
    else if (code < 0x20) out += '\\u' + code.toString(16).padStart(4, '0');
    else out += ch;
  }
  return out;
}

function quote(s) {
  return `"${escapeString(s)}"`;
}

function keyPlain(s) {
  return /^[A-Za-z_][A-Za-z0-9_.]*$/.test(s);
}

function keyOut(s) {
  return keyPlain(s) ? s : quote(s);
}

function numOut(n) {
  if (!Number.isFinite(n)) return 'null';
  return String(n);
}

function primOut(v, delim, root = false) {
  if (typeof v === 'number') return numOut(v);
  if (typeof v === 'boolean') return v ? 'true' : 'false';
  if (v === null || v === undefined) return 'null';
  if (typeof v === 'string') return needsQuote(v, delim, root) ? quote(v) : v;
  return 'null';
}

function allPrim(a) {
  return a.every(isPrimitive);
}

function buildFields(first, objs, depth) {
  if (depth > MAX_DEPTH || !isObject(first)) return null;
  const keys = Object.keys(first);
  if (keys.length === 0) return null;
  const fields = [];
  for (const key of keys) {
    const col = [];
    for (const obj of objs) {
      if (!isObject(obj) || !(key in obj) || Object.keys(obj).length !== keys.length) return null;
      col.push(obj[key]);
    }
    const allp = col.every(isPrimitive);
    if (allp) {
      fields.push({ name: key, group: null });
    } else {
      if (!col.every((v) => isObject(v) && Object.keys(v).length > 0)) return null;
      const subs = buildFields(col[0], col, depth + 1);
      if (!subs) return null;
      fields.push({ name: key, group: subs });
    }
  }
  return fields;
}

function fieldsHeader(fields, delim) {
  return `{${fields.map((f) => keyOut(f.name) + (f.group ? fieldsHeader(f.group, delim) : '')).join(delim)}}`;
}

function rowOut(fields, obj, delim) {
  const parts = [];
  const walk = (fs, o) => {
    for (const f of fs) {
      if (f.group) walk(f.group, o[f.name]);
      else parts.push(primOut(o[f.name], delim, false));
    }
  };
  walk(fields, obj);
  return parts.join(delim);
}

function delimSym(delim) {
  return delim === '\t' || delim === '|' ? delim : '';
}

function header(count, fields, { keyed = false, delim = ',', key = null } = {}) {
  return `${key ? keyOut(key) : ''}[${count}${keyed ? ':' : ''}${delimSym(delim)}]${fields ? fieldsHeader(fields, delim) : ''}:`;
}

export function toonStringify(value, opts = {}) {
  const indent = opts.indent ?? 2;
  const delim = opts.delimiter ?? ',';
  if (!Number.isInteger(indent) || indent < 1 || indent > 16) throw new Error('indent must be a whole number from 1 to 16');
  if (![',', '\t', '|'].includes(delim)) throw new Error('delimiter must be ",", "\\t" or "|"');
  const spaces = (n) => ' '.repeat(n * indent);
  let out = '';

  const inlineValues = (a) => a.map((v) => primOut(v, delim, false)).join(delim);

  const emitField = (key, v, depth, onHyphen = false) => {
    if (depth > MAX_DEPTH) throw new Error('value nests too deeply (or is circular)');
    if (!onHyphen) out += spaces(depth);
    if (Array.isArray(v)) {
      if (v.length === 0) {
        out += `${keyOut(key)}: []\n`;
        return;
      }
      if (allPrim(v)) {
        out += `${header(v.length, null, { delim, key })} ${inlineValues(v)}\n`;
        return;
      }
      const fields = isObject(v[0]) ? buildFields(v[0], v, 0) : null;
      if (fields) {
        out += `${header(v.length, fields, { delim, key })}\n`;
        for (const row of v) out += `${spaces(depth + 1)}${rowOut(fields, row, delim)}\n`;
        return;
      }
      out += `${header(v.length, null, { delim, key })}\n`;
      for (const item of v) emitItem(item, depth + 1);
      return;
    }
    if (isObject(v)) {
      const keys = Object.keys(v);
      if (keys.length === 0) {
        out += `${keyOut(key)}:\n`;
        return;
      }
      if (keys.length >= 2) {
        const vals = keys.map((k) => v[k]);
        if (vals.every((x) => isObject(x) && Object.keys(x).length > 0)) {
          const fields = buildFields(vals[0], vals, 0);
          if (fields) {
            out += `${header(keys.length, fields, { keyed: true, delim, key })}\n`;
            for (const k of keys) out += `${spaces(depth + 1)}${keyOut(k)}: ${rowOut(fields, v[k], delim)}\n`;
            return;
          }
        }
      }
      out += `${keyOut(key)}:\n`;
      for (const k of keys) emitField(k, v[k], depth + 1);
      return;
    }
    out += `${keyOut(key)}: ${primOut(v, delim, false)}\n`;
  };

  const emitItem = (v, depth) => {
    if (depth > MAX_DEPTH) throw new Error('value nests too deeply (or is circular)');
    out += spaces(depth);
    if (Array.isArray(v)) {
      if (v.length === 0) {
        out += '- [0]:\n';
      } else if (allPrim(v)) {
        out += `- [${v.length}${delimSym(delim)}]: ${inlineValues(v)}\n`;
      } else {
        out += `- [${v.length}${delimSym(delim)}]:\n`;
        for (const item of v) emitItem(item, depth + 1);
      }
      return;
    }
    if (isObject(v)) {
      const keys = Object.keys(v);
      if (keys.length === 0) {
        out += '-\n';
        return;
      }
      out += '- ';
      emitField(keys[0], v[keys[0]], depth + 1, true);
      for (let i = 1; i < keys.length; i++) emitField(keys[i], v[keys[i]], depth + 1);
      return;
    }
    out += `- ${primOut(v, delim, false)}\n`;
  };

  if (Array.isArray(value)) {
    if (value.length === 0) return '[]';
    if (allPrim(value)) {
      return `${header(value.length, null, { delim })} ${inlineValues(value)}`;
    }
    const fields = isObject(value[0]) ? buildFields(value[0], value, 0) : null;
    if (fields) {
      out += `${header(value.length, fields, { delim })}\n`;
      for (const row of value) out += `${spaces(1)}${rowOut(fields, row, delim)}\n`;
    } else {
      out += `${header(value.length, null, { delim })}\n`;
      for (const item of value) emitItem(item, 1);
    }
  } else if (isObject(value)) {
    const keys = Object.keys(value);
    if (keys.length >= 2) {
      const vals = keys.map((k) => value[k]);
      if (vals.every((x) => isObject(x) && Object.keys(x).length > 0)) {
        const fields = buildFields(vals[0], vals, 0);
        if (fields) {
          out += `${header(keys.length, fields, { keyed: true, delim })}\n`;
          for (const k of keys) out += `${spaces(1)}${keyOut(k)}: ${rowOut(fields, value[k], delim)}\n`;
        }
      }
    }
    if (!out) {
      for (const k of keys) emitField(k, value[k], 0);
    }
  } else {
    out += primOut(value, delim, true);
  }
  if (out.endsWith('\n')) out = out.slice(0, -1);
  return out;
}

// ---- parse ---------------------------------------------------------------

function unescapeString(s) {
  let out = '';
  for (let i = 0; i < s.length; i++) {
    const c = s[i];
    if (c !== '\\') {
      out += c;
      continue;
    }
    const d = s[++i];
    if (d === 'n') out += '\n';
    else if (d === 'r') out += '\r';
    else if (d === 't') out += '\t';
    else if (d === '\\') out += '\\';
    else if (d === '"') out += '"';
    else if (d === 'u') {
      const hex = s.slice(i + 1, i + 5);
      if (!/^[0-9a-fA-F]{4}$/.test(hex)) throw new Error('bad unicode escape');
      out += String.fromCharCode(parseInt(hex, 16));
      i += 4;
    } else if (d === '/') out += '/';
    else throw new Error(`bad escape \\${d}`);
  }
  return out;
}

function parsePrimToken(token) {
  const t = token.trim();
  if (t === '') throw new Error('empty value');
  if (t[0] === '"') {
    if (t.length < 2 || t[t.length - 1] !== '"') throw new Error('unterminated quoted string');
    return unescapeString(t.slice(1, -1));
  }
  if (t === 'true') return true;
  if (t === 'false') return false;
  if (t === 'null') return null;
  if (numericLike(t)) {
    const n = Number(t);
    if (!Number.isFinite(n)) throw new Error('number out of range');
    return n;
  }
  return t;
}

function splitDelimited(text, delim) {
  const out = [];
  let cur = '';
  let inQuote = false;
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (inQuote) {
      cur += c;
      if (c === '\\' && i + 1 < text.length) {
        cur += text[++i];
      } else if (c === '"') {
        inQuote = false;
      }
      continue;
    }
    if (c === '"') {
      inQuote = true;
      cur += c;
    } else if (c === delim) {
      out.push(cur);
      cur = '';
    } else {
      cur += c;
    }
  }
  if (inQuote) throw new Error('unterminated quoted string');
  out.push(cur);
  return out;
}

function parseKey(text) {
  const t = text.trim();
  if (t[0] === '"') {
    return parsePrimToken(t);
  }
  return t;
}

function parseFieldsHeader(text) {
  // `{a,b,c}` or nested `{a,b{x,y}}`
  let i = 0;
  const parseGroup = () => {
    if (text[i] !== '{') throw new Error('expected { in header');
    i++;
    const fields = [];
    let name = '';
    let group = null;
    const flush = () => {
      if (name !== '') fields.push({ name, group });
      name = '';
      group = null;
    };
    while (i < text.length) {
      const c = text[i];
      if (c === '"') {
        let j = i + 1;
        let raw = '"';
        while (j < text.length) {
          if (text[j] === '\\') {
            raw += text[j] + text[j + 1];
            j += 2;
            continue;
          }
          raw += text[j];
          if (text[j] === '"') {
            j++;
            break;
          }
          j++;
        }
        name += parsePrimToken(raw);
        i = j;
      } else if (c === ',' || c === '\t' || c === '|') {
        flush();
        i++;
      } else if (c === '{') {
        group = parseGroup();
      } else if (c === '}') {
        flush();
        i++;
        return fields;
      } else {
        name += c;
        i++;
      }
    }
    throw new Error('unterminated field header');
  };
  return parseGroup();
}

function countLeaves(fields) {
  let n = 0;
  for (const f of fields) n += f.group ? countLeaves(f.group) : 1;
  return n;
}

function setPath(obj, fields, values, offset) {
  let idx = offset;
  const assign = (fs, target) => {
    for (const f of fs) {
      if (f.group) {
        if (!isObject(target[f.name])) target[f.name] = {};
        assign(f.group, target[f.name]);
      } else {
        target[f.name] = values[idx++];
      }
    }
  };
  assign(fields, obj);
  return idx;
}

function parseDocument(text, indent) {
  const lines = text.replace(/^\uFEFF/, '').split(/\r?\n/);
  const items = [];
  for (let lineno = 0; lineno < lines.length; lineno++) {
    const line = lines[lineno];
    if (line.trim() === '') continue;
    let depth = 0;
    let i = 0;
    while (line[i] === ' ') {
      depth++;
      i++;
    }
    if (depth % indent !== 0) throw new Error(`line ${lineno + 1}: indentation is not a multiple of ${indent}`);
    items.push({ text: line.slice(i), depth: depth / indent, lineno: lineno + 1 });
  }
  if (items.length === 0) return null;

  const parseValue = (raw, lineno) => {
    const t = raw.trim();
    if (t === '[]') return [];
    // bracket header with optional key prefix
    const m = t.match(/^(?:("(?:[^"\\]|\\.)*"|[^[\]]*?))?\[(\d+)(:?)([,|\t]?)\](?:\{(.*)\})?:(.*)$/);
    if (m) {
      const count = Number(m[2]);
      const keyed = m[3] === ':';
      const delim = m[4] === '\t' ? '\t' : m[4] === '|' ? '|' : ',';
      const fieldText = m[5];
      const rest = m[6];
      const fields = fieldText !== undefined && fieldText !== '' ? parseFieldsHeader(`{${fieldText}}`) : null;
      if (rest.trim() !== '') {
        if (fields) throw new Error(`line ${lineno}: tabular header cannot have inline rows`);
        const rawKey = m[1] !== undefined && m[1] !== '' ? parseKey(m[1]) : null;
        const cells = splitDelimited(rest.trim(), delim).map(parsePrimToken);
        if (cells.length !== count) throw new Error(`line ${lineno}: expected ${count} cells, got ${cells.length}`);
        // keyed inline primitives are not part of canonical output
        return { _inline: cells, _count: count, _keyed: keyed, _key: rawKey };
      }
      const rawKey = m[1] !== undefined && m[1] !== '' ? parseKey(m[1]) : null;
      return { _header: { count, keyed, delim, fields }, _rows: [], _key: rawKey };
    }
    return parsePrimToken(t);
  };

  // Recursive line walker. Each entry either produces a value or attaches a
  // child to the structure named by the preceding key header.
  const parseBlock = (start, depth) => {
    let i = start;
    let container = null;
    let result = null;
    while (i < items.length) {
      const line = items[i];
      if (line.depth < depth) break;
      if (line.depth > depth) throw new Error(`line ${line.lineno}: unexpected indentation`);
      const t = line.text;

      if (container === null) {
        if (t.startsWith('- ') || t === '-') {
          // a list block starting at this depth
          const arr = [];
          while (i < items.length && items[i].depth === depth && (items[i].text.startsWith('- ') || items[i].text === '-')) {
            const body = items[i].text === '-' ? '' : items[i].text.slice(2);
            const lineno = items[i].lineno;
            if (body === '') {
              const child = parseBlock(i + 1, depth + 1);
              arr.push(child.value);
              i = child.next;
              continue;
            }
            const headerVal = parseValue(body, lineno);
            if (headerVal && headerVal._header) {
              const child = parseHeaderChildren(headerVal._header, i + 1, depth + 1, lineno);
              arr.push(child.value);
              i = child.next;
            } else if (body.includes(': ') || (body.includes(':') && !body.startsWith('"') && body.indexOf(':') > 0 && !numericLike(body.trim()))) {
              // inline object item on the hyphen line: `- a: 1`
              const obj = {};
              const first = body.indexOf(':');
              const key = parseKey(body.slice(0, first));
              const rest = body.slice(first + 1).trim();
              const v = parseValue(rest, lineno);
              if (v && v._header) {
                const child = parseHeaderChildren(v._header, i + 1, depth + 2, lineno);
                obj[key] = child.value;
                i = child.next;
              } else {
                obj[key] = v;
                i++;
                // subsequent keys at depth + 2 (or depth + 1 in this dialect)
                while (i < items.length && items[i].depth > depth) {
                  const sub = items[i];
                  const subVal = parseValue(sub.text, sub.lineno);
                  if (subVal && (subVal._inline !== undefined || subVal._header)) {
                    const k2 = subVal._key;
                    if (subVal._inline !== undefined) {
                      obj[k2] = subVal._inline;
                      i++;
                    } else {
                      const ch = parseHeaderChildren(subVal._header, i + 1, sub.depth + 1, sub.lineno);
                      obj[k2] = ch.value;
                      i = ch.next;
                    }
                    continue;
                  }
                  const c = sub.text.indexOf(':');
                  if (c < 0) throw new Error(`line ${sub.lineno}: expected 'key: value'`);
                  const k2 = parseKey(sub.text.slice(0, c));
                  const v2 = parseValue(sub.text.slice(c + 1), sub.lineno);
                  if (v2 && v2._header) {
                    const ch = parseHeaderChildren(v2._header, i + 1, sub.depth + 1, sub.lineno);
                    obj[k2] = ch.value;
                    i = ch.next;
                  } else {
                    obj[k2] = v2;
                    i++;
                  }
                }
              }
              arr.push(obj);
              continue;
            } else {
              arr.push(parseValue(body, lineno));
              i++;
              continue;
            }
          }
          result = arr;
          container = 'arr';
          continue;
        }
        // key: value / key[N]... lines at this depth make an object
        const obj = {};
        while (i < items.length && items[i].depth === depth) {
          const ln = items[i];
          const lineVal = parseValue(ln.text, ln.lineno);
          if (lineVal && (lineVal._inline !== undefined || lineVal._header)) {
            const key = lineVal._key;
            if (key === null || key === undefined) throw new Error(`line ${ln.lineno}: missing key`);
            if (lineVal._inline !== undefined) {
              obj[key] = lineVal._inline;
              i++;
            } else {
              const ch = parseHeaderChildren(lineVal._header, i + 1, depth + 1, ln.lineno);
              obj[key] = ch.value;
              i = ch.next;
            }
            continue;
          }
          const c = findKeyColon(ln.text);
          if (c < 0) throw new Error(`line ${ln.lineno}: expected 'key: value'`);
          const key = parseKey(ln.text.slice(0, c));
          const rest = ln.text.slice(c + 1);
          if (rest.trim() === '') {
            const ch = parseBlock(i + 1, depth + 1);
            obj[key] = ch.value;
            i = ch.next;
            continue;
          }
          const v = parseValue(rest, ln.lineno);
          if (v && v._header) {
            const ch = parseHeaderChildren(v._header, i + 1, depth + 1, ln.lineno);
            obj[key] = ch.value;
            i = ch.next;
          } else {
            obj[key] = v;
            i++;
          }
        }
        if (container === 'arr') throw new Error('mixed list and object at one depth');
        result = obj;
        return { value: result, next: i };
      }
    }
    return { value: result, next: i };
  };

  const parseHeaderChildren = (hdr, start, childDepth, lineno) => {
    if (hdr.fields) {
      const fields = hdr.fields;
      const leaves = countLeaves(fields);
      const rows = [];
      let i = start;
      if (hdr.keyed) {
        const obj = {};
        while (i < items.length && items[i].depth >= childDepth) {
          const ln = items[i];
          if (ln.depth !== childDepth) throw new Error(`line ${ln.lineno}: unexpected indentation in keyed table`);
          const c = findKeyColon(ln.text);
          const key = parseKey(ln.text.slice(0, c));
          const cells = splitDelimited(ln.text.slice(c + 1).trim(), hdr.delim).map(parsePrimToken);
          if (cells.length !== leaves) throw new Error(`line ${ln.lineno}: expected ${leaves} cells, got ${cells.length}`);
          const row = {};
          setPath(row, fields, cells, 0);
          obj[key] = row;
          i++;
        }
        return { value: obj, next: i };
      }
      while (i < items.length && items[i].depth === childDepth) {
        const ln = items[i];
        const cells = splitDelimited(ln.text, hdr.delim).map(parsePrimToken);
        if (cells.length !== leaves) throw new Error(`line ${ln.lineno}: expected ${leaves} cells, got ${cells.length}`);
        const row = {};
        setPath(row, fields, cells, 0);
        rows.push(row);
        i++;
      }
      if (rows.length !== hdr.count) throw new Error(`line ${lineno}: expected ${hdr.count} rows, got ${rows.length}`);
      return { value: rows, next: i };
    }
    if (hdr.keyed) {
      // keyed inline table (rare): `[N:]:` with `key: cells` lines
      const obj = {};
      let i = start;
      while (i < items.length && items[i].depth === childDepth) {
        const ln = items[i];
        const c = findKeyColon(ln.text);
        const key = parseKey(ln.text.slice(0, c));
        obj[key] = parsePrimToken(ln.text.slice(c + 1).trim());
        i++;
      }
      return { value: obj, next: i };
    }
    let rows = [];
    let i = start;
    if (items[start] && items[start].depth === childDepth && (items[start].text.startsWith('- ') || items[start].text === '-')) {
      const ch = parseBlock(start, childDepth);
      rows = ch.value;
      i = ch.next;
    } else {
      while (i < items.length && items[i].depth === childDepth) {
        const ln = items[i];
        const v = parseValue(ln.text, ln.lineno);
        if (v && v._header) {
          const ch = parseHeaderChildren(v._header, i + 1, childDepth + 1, ln.lineno);
          rows.push(ch.value);
          i = ch.next;
        } else {
          rows.push(v);
          i++;
        }
      }
    }
    if (rows.length !== hdr.count) throw new Error(`line ${lineno}: expected ${hdr.count} rows, got ${rows.length}`);
    return { value: rows, next: i };
  };

  // Find the colon separating a key from its value, respecting quotes and
  // brackets in key headers.
  function findKeyColon(text) {
    let inQuote = false;
    for (let i = 0; i < text.length; i++) {
      const c = text[i];
      if (inQuote) {
        if (c === '\\') i++;
        else if (c === '"') inQuote = false;
        continue;
      }
      if (c === '"') inQuote = true;
      else if (c === ':') return i;
    }
    return -1;
  }

  const first = items[0];
  if (first.text.startsWith('- ') || first.text === '-') {
    return parseBlock(0, 0).value;
  }
  const inlineHeader = parseValue(first.text, first.lineno);
  if (inlineHeader && inlineHeader._header) {
    const ch = parseHeaderChildren(inlineHeader._header, 1, 1, first.lineno);
    return ch.value;
  }
  if (inlineHeader && inlineHeader._inline) return inlineHeader._inline;
  return parseBlock(0, 0).value;
}

export function toonParse(text, opts = {}) {
  const indent = opts.indent ?? 2;
  if (!Number.isInteger(indent) || indent < 1) throw new Error('indent must be a positive whole number');
  return parseDocument(String(text), indent);
}
