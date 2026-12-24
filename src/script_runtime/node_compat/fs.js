'use strict';
// ScriptRuntime / NodeCompatibility —— 内置模块 "fs"。
// 只实现项目实际用到的同步接口，底层全部走 C++ Bridge 的 __native 原语。
const N = globalThis.__native;

const fsImpl = {
  existsSync(p) { return N.fsExists(String(p)); },
  statSync(p) {
    const st = N.fsStat(String(p));
    if (!st) { const e = new Error("ENOENT: no such file or directory, stat '" + p + "'"); e.code = 'ENOENT'; throw e; }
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
fsImpl.realpathSync = (p) => { const r = N.fsRealpath(String(p)); if (!r) throw new Error('ENOENT: ' + p); return r; };
fsImpl.realpathSync.native = fsImpl.realpathSync;

module.exports = fsImpl;
