'use strict';
// ScriptRuntime / NodeCompatibility —— 内置模块 "path"（win32 子集）。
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

module.exports = pathWin32;
