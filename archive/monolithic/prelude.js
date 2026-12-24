'use strict';
// QuickJS 主进程运行环境垫片：Node 常用子集（Buffer / process / 定时器 / path / fs / https 等）。
// 所有系统能力经由 C++ __native 原语提供，渲染层仍在独立 WebView2 进程沙箱中运行。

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
    else { s += '�'; continue; }
    for (let k = 0; k < extra && i < bytes.length; k++) cp = (cp << 6) | (bytes[i++] & 63);
    if (cp > 0xffff) {
      cp -= 0x10000;
      s += String.fromCharCode(0xd800 + (cp >> 10), 0xdc00 + (cp & 1023));
    } else s += String.fromCharCode(cp);
  }
  return s;
}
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

class Buffer extends Uint8Array {
  constructor(x) { super(x); }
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

// ---------- path (win32) ----------
const pathWin32 = (() => {
  const sep = '\\';
  function isAbsolute(p) { p = String(p); return /^[a-zA-Z]:[\\/]/.test(p) || /^\\\\/.test(p) || /^\/[^/]/.test(p); }
  function normalize(p) {
    p = String(p).replace(/\//g, '\\');
    let prefix = '';
    if (/^[a-zA-Z]:/.test(p)) { prefix = p.slice(0, 2); p = p.slice(2); }
    else if (p.startsWith('\\\\')) { prefix = '\\\\'; p = p.slice(2); }
    const abs = p.startsWith('\\');
    if (abs) p = p.slice(1);
    const parts = p.split('\\').filter((x) => x !== '' && x !== '.');
    const out = [];
    for (const part of parts) {
      if (part === '..') { if (out.length && out[out.length - 1] !== '..') out.pop(); else if (!abs) out.push('..'); }
      else out.push(part);
    }
    return prefix + (abs ? '\\' : '') + out.join('\\') || '.';
  }
  function join(...args) {
    const parts = args.filter((x) => x !== '' && x != null).map(String);
    return parts.length ? normalize(parts.join('\\')) : '.';
  }
  function dirname(p) {
    p = normalize(p);
    const i = p.lastIndexOf('\\');
    if (i <= 0) return p.slice(0, 2) || '.';
    return p.slice(0, i);
  }
  function basename(p, ext) {
    p = normalize(String(p));
    let i = p.lastIndexOf('\\');
    let b = i >= 0 ? p.slice(i + 1) : p;
    if (ext && b.endsWith(ext)) b = b.slice(0, -ext.length);
    return b;
  }
  function extname(p) { const b = basename(p); const i = b.lastIndexOf('.'); return i <= 0 ? '' : b.slice(i); }
  return { sep, join, normalize, dirname, basename, extname, isAbsolute, win32: null, resolve: (...a) => join(...a) };
})();
pathWin32.win32 = pathWin32;

// ---------- CommonJS loader + builtin modules ----------
const __moduleCache = new Map();
const __fsImpl = {
  existsSync(p) { return N.fsExists(String(p)); },
  statSync(p) {
    const st = N.fsStat(String(p));
    if (!st) { const e = new Error('ENOENT: no such file or directory, stat \'' + p + '\''); e.code = 'ENOENT'; throw e; }
    return { size: st.size, mtimeMs: st.mtimeMs, isDirectory: () => st.isDir, isFile: () => st.isFile };
  },
  lstatSync(p) { return this.statSync(p); },
  readFileSync(p, enc) {
    const u = N.fsRead(String(p));
    if (u === null || u === undefined) { const e = new Error('ENOENT: ' + p); e.code = 'ENOENT'; throw e; }
    const b = Buffer.from(u);
    return typeof enc === 'string' ? b.toString(enc) : b;
  },
  writeFileSync(p, data) {
    if (!N.fsWrite(String(p), data)) throw new Error('EIO: write failed ' + p);
  },
  readdirSync(p, opts) {
    const wt = !!(opts && opts.withFileTypes);
    const arr = N.fsReaddir(String(p), wt) || [];
    if (!wt) return arr;
    return arr.map((e) => ({ name: e.name, isDirectory: () => !!e.isDir, isFile: () => !!e.isFile }));
  },
  mkdirSync(p) { N.fsMkdirp(String(p)); },
  renameSync(a, b) { if (!N.fsRename(String(a), String(b))) throw new Error('EACCES: rename failed'); },
  rmSync(p) { N.fsRm(String(p)); },
  copyFileSync(a, b) { if (!N.fsCopy(String(a), String(b))) throw new Error('EIO: copy failed'); },
  readlinkSync(p) { const r = N.fsReadlink(String(p)); if (!r) throw new Error('EINVAL: not a link'); return r; },
};
__fsImpl.realpathSync = (p) => { const r = N.fsRealpath(String(p)); if (!r) throw new Error('ENOENT: ' + p); return r; };
__fsImpl.realpathSync.native = __fsImpl.realpathSync;

const __procHandles = new Map();
globalThis.__procData = (id, u8) => {
  const rec = __procHandles.get(id);
  if (rec) for (const fn of rec.data) fn(Buffer.from(u8));
};
globalThis.__procExit = (id) => {
  const rec = __procHandles.get(id);
  if (rec) { __procHandles.delete(id); for (const fn of rec.exit) fn(0); }
};

const __builtins = {
  fs: __fsImpl,
  path: pathWin32,
  os: {
    hostname: () => N.hostname(),
    userInfo: () => ({ username: N.username() }),
    tmpdir: () => N.getEnv('TEMP') || 'C:\\Windows\\Temp',
  },
  crypto: {
    createHash(alg) {
      let acc = '';
      return { update(s) { acc += String(s); return this; }, digest(enc = 'hex') { return N.md5Hex(acc); } };
    },
  },
  zlib: { deflateSync(b) { return b; } },
  electron: {
    shell: {
      openExternal(u) { N.shellOpen(String(u)); return Promise.resolve(); },
      openPath(p) { N.shellOpen(String(p)); return Promise.resolve(''); },
    },
  },
  child_process: {
    spawn(exe, args = [], opts = {}) {
      const id = N.procSpawn(String(exe));
      const rec = { data: [], exit: [] };
      if (id < 0) { setTimeout(() => rec.exit.forEach((f) => f(-1)), 0); }
      __procHandles.set(id, rec);
      return {
        pid: id,
        stdin: { write(s) { return id >= 0 && N.procWrite(id, String(s)); }, on() {} },
        stdout: { setEncoding() {}, on(ev, fn) { if (ev === 'data') rec.data.push(fn); } },
        stderr: { setEncoding() {}, on() {} },
        on(ev, fn) { if (ev === 'exit') rec.exit.push(fn); return this; },
        kill() { N.procKill(id); },
        unref() {},
      };
    },
  },
  https: {
    get(url, opts = {}, cb) {
      const hdr = opts.headers || {};
      const headerLines = Object.entries(hdr).map(([k, v]) => k + ': ' + v).join('\r\n');
      const timeoutMs = opts.timeout || 8000;
      const state = { done: false, handlers: {}, destroyed: false, timers: [] };
      const res = {
        statusCode: 0,
        headers: {},
        resume() {},
        on(ev, fn) { (state.handlers[ev] || (state.handlers[ev] = [])).push(fn); return this; },
        emit(ev, arg) { for (const f of (state.handlers[ev] || [])) f(arg); },
      };
      const req = {
        on(ev, fn) { (state[ev + 'Fns'] || (state[ev + 'Fns'] = [])).push(fn); return this; },
        destroy() { state.destroyed = true; },
      };
      const fail = (err) => {
        if (state.done || state.destroyed) return;
        state.done = true;
        state.timers.forEach(clearTimeout);
        (state.errorFns || []).forEach((f) => f(err || new Error('network')));
      };
      const timer = setTimeout(() => {
        (state.timeoutFns || []).forEach((f) => f());
        fail(new Error('timeout'));
      }, timeoutMs + 500);
      state.timers.push(timer);
      N.httpGet(String(url), headerLines, timeoutMs, 1024 * 1024).then((r) => {
        if (state.done || state.destroyed) return;
        clearTimeout(timer);
        const status = r.status || 0;
        res.statusCode = status;
        res.headers['retry-after'] = r.retryAfter ? String(r.retryAfter) : undefined;
        res.headers['Retry-After'] = res.headers['retry-after'];
        try { cb(res); } catch (e) { console.error('[https] cb error', e.message); }
        if (status !== 200) return;
        setTimeout(() => {
          if (state.done || state.destroyed) return;
          state.done = true;
          const raw = String(r.body || '');
          const bytes = Buffer.from(raw, 'utf8');
          const CH = 65536;
          for (let i = 0; i < bytes.length; i += CH) res.emit('data', bytes.subarray(i, Math.min(bytes.length, i + CH)));
          res.emit('end');
        }, 0);
      }).catch(fail);
      return req;
    },
  },
};

function __resolveModule(request, fromDir) {
  if (Object.prototype.hasOwnProperty.call(__builtins, request)) return 'builtin:' + request;
  if (!request.startsWith('.') && !/^[a-zA-Z]:[\\/]/.test(request)) return 'missing:' + request;
  let full = request.startsWith('.') ? pathWin32.join(fromDir, request) : request;
  if (N.fsExists(full) && N.fsStat(full).isFile) return full;
  if (N.fsExists(full + '.js')) return full + '.js';
  const idx = pathWin32.join(full, 'index.js');
  if (N.fsExists(idx)) return idx;
  throw new Error('Cannot find module \'' + request + '\' from ' + fromDir);
}

function __loadModule(filename) {
  if (filename.startsWith('builtin:')) return __builtins[filename.slice(8)];
  const cached = __moduleCache.get(filename);
  if (cached) return cached.exports;
  const code = N.fsReadUtf8(filename);
  if (code === null || code === undefined) throw new Error('Cannot read module file ' + filename);
  const mod = { exports: {}, filename };
  __moduleCache.set(filename, mod);
  const dir = pathWin32.dirname(filename);
  const localRequire = (req) => {
    const r = __resolveModule(req, dir);
    if (r.startsWith('missing:')) throw new Error('Module not found: ' + req);
    return __loadModule(r);
  };
  const fn = new Function('require', 'module', 'exports', '__filename', '__dirname', code + '\n//# sourceURL=' + filename);
  fn(localRequire, mod, mod.exports, filename, dir);
  return mod.exports;
}

globalThis.__requireHost = (relOrAbs) => __loadModule(__resolveModule(relOrAbs, (globalThis.__appRoot || '.') + '/js'));
