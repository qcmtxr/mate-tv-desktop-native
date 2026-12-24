'use strict';
// ScriptRuntime / NodeCompatibility —— 内置模块 "os"（子集）。
const N = globalThis.__native;
module.exports = {
  hostname: () => N.hostname(),
  userInfo: () => ({ username: N.username() }),
  tmpdir: () => N.getEnv('TEMP') || 'C:\\Windows\\Temp',
};
