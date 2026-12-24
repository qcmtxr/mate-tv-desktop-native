'use strict';
// ScriptRuntime / NodeCompatibility —— 内置模块 "crypto"（仅 md5，项目用于图标缓存键）。
const N = globalThis.__native;
module.exports = {
  createHash(alg) {
    let acc = '';
    return { update(s) { acc += String(s); return this; }, digest(enc = 'hex') { return N.md5Hex(acc); } };
  },
};
