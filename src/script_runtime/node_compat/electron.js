'use strict';
// ScriptRuntime / NodeCompatibility —— 内置模块 "electron"（仅 shell 子集）。
const N = globalThis.__native;
module.exports = {
  shell: {
    openExternal(u) { N.shellOpen(String(u)); return Promise.resolve(); },
    openPath(p) { N.shellOpen(String(p)); return Promise.resolve(''); },
  },
};
