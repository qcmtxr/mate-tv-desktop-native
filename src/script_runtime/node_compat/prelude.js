'use strict';
// ScriptRuntime / NodeCompatibility —— 宿主端全局垫片。
// 只实现项目实际用到的 Node 接口：console、定时器、Buffer、TextEncoder/Decoder、
// URL/URLSearchParams、process。模块加载由 ModuleLoader（C++）负责，此处不重复实现。
// 所有系统能力经由 C++ Bridge 暴露的 __native 原语提供。

const N = globalThis.__native;

function __fmt(v) {
  if (typeof v === 'string') return v;
  if (v instanceof Error) return v.stack || v.message;
  try { return JSON.stringify(v); } catch (_) { return String(v); }
}
globalThis.console = {
  log: (...a) => N.log('info', a.map(__fmt).join(' ')),
  warn: (...a) => N.log('warn', a.map(__fmt).join(' ')),
  error: (...a) => N.log('error', a.map(__fmt).join(' ')),
};
globalThis.global = globalThis;

globalThis.setTimeout = (fn, ms = 0, ...rest) => __nativeSetTimeout(rest.length ? () => fn(...rest) : (typeof fn === 'string' ? new Function(fn) : fn), ms);
globalThis.setInterval = (fn, ms = 0, ...rest) => __nativeSetInterval(rest.length ? () => fn(...rest) : fn, ms);
globalThis.clearTimeout = (id) => __nativeClearTimer(id);
globalThis.clearInterval = (id) => __nativeClearTimer(id);
globalThis.setImmediate = (fn) => __nativeSetImmediate(fn, 0);
globalThis.clearImmediate = (id) => __nativeClearTimer(id);

// ---------- UTF-8 / Base64 ----------
function utf8Encode(str) {
  const out = [];
  for (let i = 0; i < str.length; i++) {
    let c = str.charCodeAt(i);
    if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
      const c2 = str.charCodeAt(i + 1);
      if (c2 >= 0xdc00 && c2 <= 0xdfff) { c = 0x10000 + ((c - 0xd800) << 10) + (c2 - 0xdc00); i++; }
    }
    if (c < 0x80) out.push(c);
    else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 63));
    else if (c < 0x10000) out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    else out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
  }
  return out;
}
function utf8Decode(bytes) {
  let s = '', i = 0;
  while (i < bytes.length) {
    let b = bytes[i++];
    if (b < 0x80) { s += String.fromCharCode(b); continue; }
    let cp = 0, extra = 0;
    if ((b & 0xe0) === 0xc0) { cp = b & 0x1f; extra = 1; }
    else if ((b & 0xf0) === 0xe0) { cp = b & 0x0f; extra = 2; }
    else if ((b & 0xf8) === 0xf0) { cp = b & 7; extra = 3; }
    else { s += '\ufffd'; continue; }
    for (let k = 0; k < extra && i < bytes.length; k++) cp = (cp << 6) | (bytes[i++] & 63);
    if (cp > 0xffff) {
      cp -= 0x10000;
      s += String.fromCharCode(0xd800 + (cp >> 10), 0xdc00 + (cp & 1023));
    } else s += String.fromCharCode(cp);
  }
  return s;
}
globalThis.__ncUtf8Encode = utf8Encode;
globalThis.__ncUtf8Decode = utf8Decode;

const B64_CHARS = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
function b64Encode(bytes) {
  let out = '';
  for (let i = 0; i < bytes.length; i += 3) {
    const a = bytes[i], b = i + 1 < bytes.length ? bytes[i + 1] : 0, c = i + 2 < bytes.length ? bytes[i + 2] : 0;
    const n = (a << 16) | (b << 8) | c;
    out += B64_CHARS[(n >> 18) & 63] + B64_CHARS[(n >> 12) & 63] +
      (i + 1 < bytes.length ? B64_CHARS[(n >> 6) & 63] : '=') +
      (i + 2 < bytes.length ? B64_CHARS[n & 63] : '=');
  }
  return out;
}
function b64Decode(str) {
  const clean = str.replace(/[^A-Za-z0-9+/]/g, '');
  const out = [];
  for (let i = 0; i < clean.length; i += 4) {
    const n = (B64_CHARS.indexOf(clean[i]) << 18) | (B64_CHARS.indexOf(clean[i + 1]) << 12) |
      (B64_CHARS.indexOf(clean[i + 2] || 'A') << 6) | B64_CHARS.indexOf(clean[i + 3] || 'A');
    out.push((n >> 16) & 255);
    if (i + 2 < clean.length) out.push((n >> 8) & 255);
    if (i + 3 < clean.length) out.push(n & 255);
  }
  return new Uint8Array(out);
}
globalThis.__ncB64Encode = b64Encode;
globalThis.__ncB64Decode = b64Decode;

class Buffer extends Uint8Array {
  // 三参形式必须透传：%TypedArray%.prototype.subarray 通过 species 构造
  // new Buffer(arrayBuffer, byteOffset, length) 生成视图，只传 x 会退化成整块视图，
  // 进而让 subarray/copy/concat/toString(enc,start,end) 全部错位。
  constructor(x, offset, length) { super(x, offset, length); }
  static alloc(n, fill = 0) { const b = new Buffer(Math.max(0, n | 0)); if (fill) b.fill(fill); return b; }
  static from(data, enc = 'utf8', len) {
    if (typeof data === 'string') {
      const encL = String(enc || 'utf8').toLowerCase();
      let bytes;
      if (encL === 'utf16le' || encL === 'ucs2') {
        bytes = new Uint8Array(data.length * 2);
        for (let i = 0; i < data.length; i++) { const c = data.charCodeAt(i); bytes[i * 2] = c & 255; bytes[i * 2 + 1] = (c >> 8) & 255; }
      } else if (encL === 'latin1' || encL === 'binary' || encL === 'ascii') {
        bytes = new Uint8Array(data.length);
        for (let i = 0; i < data.length; i++) bytes[i] = data.charCodeAt(i) & 255;
      } else if (encL === 'base64') {
        bytes = b64Decode(data);
      } else {
        bytes = new Uint8Array(utf8Encode(data));
      }
      const b = new Buffer(bytes.length);
      b.set(bytes);
      return b;
    }
    if (data instanceof ArrayBuffer) return new Buffer(new Uint8Array(data));
    if (ArrayBuffer.isView(data)) {
      const u = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
      const b = new Buffer(u.length); b.set(u); return b;
    }
    if (Array.isArray(data)) { const b = new Buffer(data.length); for (let i = 0; i < data.length; i++) b[i] = data[i] & 255; return b; }
    throw new TypeError('Buffer.from unsupported');
  }
  static concat(list, totalLength) {
    let total = totalLength;
    if (total === undefined) { total = 0; for (const x of list) total += x.length; }
    const out = new Buffer(total);
    let off = 0;
    for (const x of list) { if (off >= total) break; out.set(x.subarray(0, Math.min(x.length, total - off)), off); off += x.length; }
    return out;
  }
  toString(enc = 'utf8', start = 0, end = this.length) {
    const sub = this.subarray(Math.max(0, start | 0), Math.min(this.length, end | 0));
    const e = String(enc).toLowerCase();
    if (e === 'utf16le' || e === 'ucs2') {
      let s = '';
      for (let i = 0; i + 1 < sub.length; i += 2) s += String.fromCharCode(sub[i] | (sub[i + 1] << 8));
      return s;
    }
    if (e === 'latin1' || e === 'binary') { let s = ''; for (let i = 0; i < sub.length; i++) s += String.fromCharCode(sub[i]); return s; }
    if (e === 'base64') return b64Encode(sub);
    if (e === 'hex') { let s = ''; for (let i = 0; i < sub.length; i++) s += sub[i].toString(16).padStart(2, '0'); return s; }
    return utf8Decode(sub);
  }
  writeUInt32LE(v, off = 0) { this[off] = v & 255; this[off + 1] = (v >>> 8) & 255; this[off + 2] = (v >>> 16) & 255; this[off + 3] = (v >>> 24) & 255; return off + 4; }
  writeUInt32BE(v, off = 0) { this[off] = (v >>> 24) & 255; this[off + 1] = (v >>> 16) & 255; this[off + 2] = (v >>> 8) & 255; this[off + 3] = v & 255; return off + 4; }
  writeUInt16LE(v, off = 0) { this[off] = v & 255; this[off + 1] = (v >>> 8) & 255; return off + 2; }
  readUInt32LE(off = 0) { return (this[off] | (this[off + 1] << 8) | (this[off + 2] << 16) | (this[off + 3] << 24)) >>> 0; }
  readUInt32BE(off = 0) { return (((this[off] << 24) >>> 0) + (this[off + 1] << 16) + (this[off + 2] << 8) + this[off + 3]) >>> 0; }
  readUInt16LE(off = 0) { return (this[off] | (this[off + 1] << 8)) >>> 0; }
  readInt32LE(off = 0) { return (this[off] | (this[off + 1] << 8) | (this[off + 2] << 16) | (this[off + 3] << 24)); }
  readBigUInt64LE(off = 0) {
    let v = 0n;
    for (let i = 7; i >= 0; i--) v = (v << 8n) | BigInt(this[off + i]);
    return v;
  }
  writeBigUInt64LE(v, off = 0) {
    let b = BigInt(v);
    for (let i = 0; i < 8; i++) { this[off + i] = Number(b & 255n); b >>= 8n; }
    return off + 8;
  }
  copy(target, targetStart = 0, sourceStart = 0, sourceEnd = this.length) {
    target.set(this.subarray(sourceStart, sourceEnd), targetStart);
    return Math.max(0, sourceEnd - sourceStart);
  }
}
globalThis.Buffer = Buffer;
globalThis.TextEncoder = class TextEncoder { encode(s) { return new Uint8Array(utf8Encode(String(s))); } };
globalThis.TextDecoder = class TextDecoder { decode(u) { return utf8Decode(u || new Uint8Array(0)); } };

// ---------- URLSearchParams (application/x-www-form-urlencoded) ----------
function formEncode(s) {
  const bytes = utf8Encode(String(s));
  let out = '';
  for (const b of bytes) {
    const ch = String.fromCharCode(b);
    if ((b >= 48 && b <= 57) || (b >= 65 && b <= 90) || (b >= 97 && b <= 122) || b === 42 || b === 45 || b === 46 || b === 95) out += ch;
    else if (b === 32) out += '+';
    else out += '%' + b.toString(16).toUpperCase().padStart(2, '0');
  }
  return out;
}
function formDecode(s) {
  const bytes = [];
  const str = String(s).replace(/\+/g, ' ');
  for (let i = 0; i < str.length; i++) {
    if (str[i] === '%' && i + 2 < str.length) {
      const n = parseInt(str.slice(i + 1, i + 3), 16);
      if (!Number.isNaN(n)) { bytes.push(n); i += 2; continue; }
    }
    bytes.push(str.charCodeAt(i) & 255);
  }
  return utf8Decode(bytes);
}
globalThis.URLSearchParams = class URLSearchParams {
  constructor(init) {
    this._e = [];
    if (init === undefined || init === null) return;
    if (typeof init === 'string') {
      const s = init.startsWith('?') ? init.slice(1) : init;
      if (!s) return;
      for (const part of s.split('&')) {
        if (!part) continue;
        const eq = part.indexOf('=');
        if (eq === -1) this.append(formDecode(part), '');
        else this.append(formDecode(part.slice(0, eq)), formDecode(part.slice(eq + 1)));
      }
    } else if (Array.isArray(init)) {
      for (const [k, v] of init) this.append(k, v);
    } else if (typeof init === 'object') {
      for (const k of Object.keys(init)) this.append(k, init[k]);
    }
  }
  append(k, v) { this._e.push([String(k), String(v)]); }
  set(k, v) {
    k = String(k); v = String(v);
    let found = false;
    this._e = this._e.filter(([ek, ev]) => {
      if (ek !== k) return true;
      if (!found) { found = true; return true; }
      return false;
    });
    if (found) for (const e of this._e) if (e[0] === k) e[1] = v;
    else this._e.push([k, v]);
  }
  get(k) { k = String(k); for (const [ek, ev] of this._e) if (ek === k) return ev; return null; }
  toString() { return this._e.map(([k, v]) => formEncode(k) + '=' + formEncode(v)).join('&'); }
};

globalThis.URL = class URL {
  constructor(u) {
    this.href = String(u);
    const qi = this.href.indexOf('?');
    this.search = qi >= 0 ? this.href.slice(qi) : '';
    this.searchParams = new URLSearchParams(this.search);
    const m = this.href.match(/^([a-z][a-z0-9+.-]*:)\/\/([^/?#]*)/i);
    this.protocol = m ? m[1] : '';
    this.host = m ? m[2] : '';
  }
};

globalThis.process = {
  env: new Proxy({}, { get: (t, k) => N.getEnv(String(k)), set: () => true, ownKeys: () => [] }),
  platform: 'win32',
  arch: 'x64',
  pid: 1,
  version: 'v22.0.0',
};
