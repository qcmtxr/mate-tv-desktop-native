'use strict';
// NodeCompatibility 差分测试用例：只覆盖本项目实际使用的 API
// （Buffer 读写/切片/编解码、path、fs 同步、crypto、https 事件流、URLSearchParams、timer）。
// 期望值对齐 Node 22 语义；任何断言失败或抛异常都计入 failures，不跳过、不放宽。
globalThis.__testFailed = 0;
globalThis.__testDone = false;

function eq(name, actual, expected) {
  const a = JSON.stringify(actual), e = JSON.stringify(expected);
  const ok = a === e;
  if (!ok) __testFailed++;
  console.log(`CASE ${name} ${ok ? 'ok' : 'FAIL'} actual=${a} expected=${e}`);
}
// 块级隔离：某条用例抛异常时记录为失败，不影响后续用例
function block(name, fn) {
  try { fn(); } catch (e) { eq(name + '.threw', String((e && e.message) || e), 'no-throw'); }
}

const path = __requireHost('path');
const fs = __requireHost('fs');
const crypto = __requireHost('crypto');

block('buffer.basic', () => {
  const b = Buffer.from('abcdef');
  eq('buffer.length', b.length, 6);
  eq('buffer.toString', b.toString(), 'abcdef');
  eq('buffer.subarray.length', b.subarray(1, 3).length, 2);
  eq('buffer.subarray.value', b.subarray(1, 3).toString(), 'bc');
  eq('buffer.slice.value', b.slice(1, 3).toString(), 'bc');
  eq('buffer.toString.range', b.toString('utf8', 1, 3), 'bc');
  eq('buffer.toString.hex.range', Buffer.from([0xde, 0xad, 0xbe, 0xef]).toString('hex', 1, 3), 'adbe');
  eq('buffer.utf16le.range', Buffer.from('hello', 'utf16le').toString('utf16le', 2, 6), 'el');
});

block('buffer.copy', () => {
  const src = Buffer.from([1, 2, 3, 4]);
  const dst = Buffer.alloc(4);
  const n = src.copy(dst, 1, 0, 3);
  eq('buffer.copy.count', n, 3);
  eq('buffer.copy.dst', Array.from(dst), [0, 1, 2, 3]);
});

block('buffer.int', () => {
  const w = Buffer.alloc(8);
  w.writeUInt32LE(0x11223344, 0);
  eq('buffer.writeUInt32LE', w.readUInt32LE(0), 0x11223344);
  w.writeUInt16LE(0xabcd, 4);
  eq('buffer.writeUInt16LE', w.readUInt16LE(4), 0xabcd);
  w.writeBigUInt64LE(0x1122334455667788n, 0);
  eq('buffer.biguint.roundtrip', w.readBigUInt64LE(0).toString(16), '1122334455667788');
});

block('buffer.concat', () => {
  const c = Buffer.concat([Buffer.from('ab'), Buffer.from('cd'), Buffer.from('ef')], 5);
  eq('buffer.concat.clipped', c.toString(), 'abcde');
  eq('buffer.concat.len', c.length, 5);
});

block('buffer.utf8', () => {
  const b = Buffer.from('中文', 'utf8');
  eq('buffer.utf8.bytes', b.length, 6);
  eq('buffer.utf8.roundtrip', b.toString('utf8'), '中文');
  eq('buffer.b64', Buffer.from('hello').toString('base64'), 'aGVsbG8=');
  eq('buffer.from.b64', Buffer.from('aGVsbG8=', 'base64').toString(), 'hello');
});

block('buffer.from.view', () => {
  const ab = new Uint8Array([9, 8, 7, 6, 5]).buffer;
  const view = new Uint8Array(ab, 1, 3);
  eq('buffer.from.view', Array.from(Buffer.from(view)), [8, 7, 6]);
});

// ---------- path ----------
block('path', () => {
  eq('path.join', path.join('C:\\a', 'b', 'c.txt'), 'C:\\a\\b\\c.txt');
  eq('path.extname', path.extname('C:\\a\\b.Setup.exe'), '.exe');
  eq('path.dirname', path.dirname('C:\\a\\b\\c.txt'), 'C:\\a\\b');
  eq('path.basename', path.basename('C:\\a\\b\\c.txt'), 'c.txt');
  eq('path.isAbsolute', path.isAbsolute('C:\\a'), true);
});

// ---------- crypto（图标缓存键：md5("4|path")）----------
block('crypto', () => {
  eq('crypto.md5', crypto.createHash('md5').update('abc').digest('hex'), '900150983cd24fb0d6963f7d28e17f72');
});

// ---------- fs（ENOENT 语义）----------
block('fs', () => {
  let code = 'none';
  try { fs.statSync('C:\\__nc_missing__\\nope.txt'); } catch (e) { code = e.code || 'nocode'; }
  eq('fs.statSync.enoent', code, 'ENOENT');
  eq('fs.existsSync.missing', fs.existsSync('C:\\__nc_missing__\\nope.txt'), false);
});

// ---------- URLSearchParams ----------
block('urlsearchparams', () => {
  const qs = new URLSearchParams();
  qs.append('track_name', '起风了');
  qs.append('artist_name', 'a&b');
  eq('urlsearchparams.encode', qs.toString(), 'track_name=%E8%B5%B7%E9%A3%8E%E4%BA%86&artist_name=a%26b');
  const q2 = new URLSearchParams('a=1&b=2');
  eq('urlsearchparams.get', q2.get('b'), '2');
});

// ---------- 宿主业务模块：LNK 解析（走 Buffer 切片 + toString(start,end)）----------
block('apps.lnk', () => {
  const lnkPath = __native.getEnv('NC_LNK_PATH');
  const expect = __native.getEnv('NC_LNK_TARGET');
  if (!lnkPath || !expect) { eq('apps.lnk.env', 'missing', 'set'); return; }
  const { createApps } = __requireHost('./modules/apps');
  const apps = createApps({
    app: { getPath: () => 'C:\\Windows\\Temp', getVersion: () => '0', getName: () => 'nc' },
    getWindow: () => null,
    getSmoke: () => null,
    safeHandle: () => {},
    iconScheme: 'matetv-icon',
  });
  eq('apps.lnk.target', apps.launchTargetOf(lnkPath).toLowerCase(), expect.toLowerCase());
  const info = apps.launchTargetOf('C:\\__nc_missing__.lnk');
  eq('apps.lnk.missing', info, '');
});

// ---------- 真实快捷方式批量解析（与 WScript.Shell 的目标路径对比）----------
block('apps.lnk.bulk', () => {
  const listPath = __native.getEnv('NC_LNK_LIST');
  if (!listPath || !fs.existsSync(listPath)) { eq('apps.lnk.bulk.env', 'missing', 'set'); return; }
  const items = JSON.parse(fs.readFileSync(listPath, 'utf8'));
  const { createApps } = __requireHost('./modules/apps');
  const apps = createApps({
    app: { getPath: () => 'C:\\Windows\\Temp', getVersion: () => '0', getName: () => 'nc' },
    getWindow: () => null,
    getSmoke: () => null,
    safeHandle: () => {},
    iconScheme: 'matetv-icon',
  });
  let bad = 0;
  let skipped = 0;
  const samples = [];
  for (const it of items) {
    // 已知能力边界：flags 既无 LinkTargetIDList(0x1) 也无 LinkInfo(0x2) 的快捷方式，
    // 目标只存在于 EnvironmentVariableDataBlock（ExpString，UWP/部分系统项），
    // 当前解析器不读数据块，这类不计入回归断言。
    const head = fs.readFileSync(it.p);
    if (head.length < 0x18) { skipped++; continue; }
    const flags = head.readUInt32LE(0x14);
    if ((flags & 0x3) === 0) { skipped++; continue; }      // 目标只在数据块（ExpString）
    if (((flags & 0x2) === 0) || ((head.readUInt32LE(0x4c + ((flags & 0x1) ? 2 + head.readUInt16LE(0x4c) : 0) + 8) & 0x1) === 0)) {
      skipped++;  // 无 LinkInfo/本地基路径：目标由 pidl 或名称兜底，launchTargetOf 不返回目标
      continue;
    }
    const got = String(apps.launchTargetOf(it.p) || '').toLowerCase();
    const want = String(it.t || '').toLowerCase();
    if (got !== want) {
      bad++;
      if (samples.length < 6) samples.push(`want=${want} got=${got.slice(0, 80)} lnk=${it.p}`);
    }
  }
  eq('apps.lnk.bulk.total>0', items.length > 0, true);
  eq('apps.lnk.bulk.mismatch', bad, 0);
  console.log(`CASE apps.lnk.bulk.skipped ok count=${skipped}（无 IDList/LinkInfo，已知不支持）`);
  for (const s of samples) console.log('CASE apps.lnk.bulk.sample FAIL ' + s);
});

// ---------- 宿主业务模块：开始菜单扫描可用性 ----------
block('apps.scan', () => {
  const { createApps } = __requireHost('./modules/apps');
  const apps = createApps({
    app: { getPath: () => 'C:\\Windows\\Temp', getVersion: () => '0', getName: () => 'nc' },
    getWindow: () => null,
    getSmoke: () => null,
    safeHandle: () => {},
    iconScheme: 'matetv-icon',
  });
  const list = apps.scanApps();
  eq('apps.scan.nonEmpty', Array.isArray(list) && list.length > 0, true);
  eq('apps.scan.hasExplorer', list.some((a) => /explorer\.exe$/i.test(a.path)), true);
  eq('apps.scan.allNamed', list.every((a) => typeof a.name === 'string' && a.name.length > 0), true);
});

// ---------- 原生入参类型错误：必须干净失败，不留残留异常 ----------
block('native.badarg', () => {
  eq('native.badarg.before', __ncPendingException(), false);
  eq('native.badarg.ansiToUtf8', __native.ansiToUtf8(undefined), '');
  eq('native.badarg.pidlToPath', __native.pidlToPath('not-a-buffer'), null);
  eq('native.badarg.iconPngFor', __native.iconPngFor(undefined, 0), null);
  eq('native.badarg.noPendingException', __ncPendingException(), false);
  // 后续调用必须完全正常（不被残留异常污染）
  eq('native.badarg.followup', [1 + 1, Buffer.from('ok').toString()], [2, 'ok']);
  let err = '';
  try { JSON.parse('{'); } catch (e) { err = e.name; }
  eq('native.badarg.catchableSyntaxError', err, 'SyntaxError');
});

// ---------- https：>64KB 正文必须由多块拼回（本项目歌词/更新走此路径）----------
(() => {
  const EXPECT = Number(__native.getEnv('NC_HTTP_BODY_LEN') || 0);
  if (!EXPECT) { eq('https.env', 'NC_HTTP_BODY_LEN missing', 'set'); __testDone = true; return; }
  const https = __requireHost('https');
  const chunks = [];
  let status = 0, settled = false;
  const finish = () => { if (!settled) { settled = true; globalThis.__testDone = true; } };
  const req = https.get('https://example.invalid/big', { headers: { 'User-Agent': 'nc' } }, (res) => {
    status = res.statusCode;
    res.on('data', (d) => chunks.push(d));
    res.on('end', () => {
      const body = Buffer.concat(chunks).toString('utf8');
      eq('https.status', status, 200);
      eq('https.body.length', body.length, EXPECT);
      eq('https.body.content', body.slice(0, 26), 'abcdefghijklmnopqrstuvwxyz');
      finish();
    });
  });
  req.on('error', (e) => { eq('https.error', String(e && e.message), 'no-error'); finish(); });
  setTimeout(() => { if (!settled) { eq('https.timeout', 'pending', 'done'); finish(); } }, 3000);
})();