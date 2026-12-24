'use strict';
// 检查更新（0.2.6 → 网络层重做 2026-12-25）：主进程直查 GitHub Releases API，渲染层不直接联网。
// - 仅由设置面板手动触发，启动时零额外请求，不拖慢冷启动
// - 宿主网络层默认直连（WinHTTP NO_PROXY，不读也不依赖系统代理）；检查更新时：
//   ① 直连 GitHub API（4s）；② 失败时若本机已有加速器在监听（Clash Verge mixed-port），
//      仅对本次请求显式走该本机端口重试；仍失败则返回失败并提示用户自行开启加速器后重试。
//      **不启动任何进程、不改系统代理**（加速器由用户自己开）。
// - 单请求超时 / 256KB 上限；失败返回 ok:false，不重试风暴
// - 不携带账号、设备标识或安装路径，只有 UA 中的版本号
// - 打开发布页固定指向本仓库 releases/latest，不接受渲染层传入任意 URL
// - SMOKE_TEST 下返回固定 mock，绝不触外网
const fs = require('fs');
const path = require('path');
const https = require('https');
const { shell } = require('electron');

const API = 'https://api.github.com/repos/qcmtxr/mate-tv-desktop/releases/latest';
const RELEASES = 'https://github.com/qcmtxr/mate-tv-desktop/releases/latest';
const TIMEOUT_MS = 8000;
const DIRECT_TIMEOUT_MS = 4000;
const LOCAL_PROXY_TIMEOUT_MS = 5000;
const MAX_RESP_BYTES = 256 * 1024;

function parseVersion(v) {
  const m = /^v?(\d+)\.(\d+)\.(\d+)(?:[-+].*)?$/i.exec(String(v || '').trim());
  return m ? [Number(m[1]), Number(m[2]), Number(m[3])] : null;
}
function newer(remote, local) {
  const a = parseVersion(remote), b = parseVersion(local);
  if (!a || !b) return false;
  for (let i = 0; i < 3; i++) if (a[i] !== b[i]) return a[i] > b[i];
  return false;
}

function httpJson(url, version, opts) {
  const o = opts || {};
  const timeoutMs = o.timeoutMs || TIMEOUT_MS;
  const proxy = o.proxy || '';
  return new Promise((resolve) => {
    let done = false;
    const finish = (r) => { if (!done) { done = true; resolve(r); } };
    let req;
    try {
      req = https.get(url, {
        headers: { 'User-Agent': 'MateTV-Desktop/' + version, Accept: 'application/vnd.github+json' },
        timeout: timeoutMs,
        proxy,
      }, (res) => {
        const status = res.statusCode || 0;
        if (status !== 200) { res.resume(); finish({ status, body: null }); return; }
        let size = 0;
        const chunks = [];
        res.on('data', (c) => {
          size += c.length;
          if (size > MAX_RESP_BYTES) { req.destroy(); finish({ status: 413, body: null }); return; }
          chunks.push(c);
        });
        res.on('end', () => {
          try { finish({ status, body: JSON.parse(Buffer.concat(chunks).toString('utf8')) }); }
          catch { finish({ status: 0, body: null }); }
        });
        res.on('error', () => finish({ status: 0, body: null }));
      });
      req.on('timeout', () => { try { req.destroy(); } catch { /* 已销毁 */ } finish({ status: 0, body: null }); });
      req.on('error', () => finish({ status: 0, body: null }));
    } catch { finish({ status: 0, body: null }); }
  });
}

// 用户自行开启 Clash Verge 后，其本机混合端口（clash-verge.yaml 的 mixed-port，默认 7897）即可用。
// 这里只读端口配置用于探测，不拉进程、不改系统代理。
function localAcceleratorPort() {
  try {
    const appdata = (typeof process !== 'undefined' && process.env && process.env.APPDATA) || '';
    const dir = path.join(String(appdata), 'io.github.clash-verge-rev.clash-verge-rev');
    for (const f of ['clash-verge.yaml', 'config.yaml']) {
      const p = path.join(dir, f);
      if (!fs.existsSync(p)) continue;
      const m = /^\s*mixed-port:\s*(\d+)/m.exec(String(fs.readFileSync(p, 'utf8')));
      if (m) { const n = Number(m[1]); if (n > 0 && n < 65536) return n; }
    }
  } catch { /* 用默认端口 */ }
  return 7897;
}

function createUpdate({ safeHandle, version, getSmoke }) {
  safeHandle('check-update', async () => {
    if (typeof getSmoke === 'function' && getSmoke()) {
      return { ok: true, available: false, current: version, latest: version, url: RELEASES, mock: true };
    }
    // 测试钩子：跳过直连，单独验证"本机已有加速器端口时经其重试"
    const skipDirect = typeof process !== 'undefined' && process.env && process.env.MATE_VERIFY_UPDATE_SKIP_DIRECT === '1';
    let r = skipDirect ? { status: 0, body: null } : await httpJson(API, version, { timeoutMs: DIRECT_TIMEOUT_MS });
    let viaLocalProxy = '';
    if (!(r.status === 200 && r.body) && (r.status === 0 || r.status === 403 || r.status >= 500)) {
      const port = localAcceleratorPort();
      const proxy = 'http://127.0.0.1:' + port;
      console.log('[update] direct failed status=' + r.status + '; retry via local accelerator proxy port=' + port);
      const rr = await httpJson(API, version, { proxy, timeoutMs: LOCAL_PROXY_TIMEOUT_MS });
      if (rr.status === 200 && rr.body) {
        console.log('[update] local accelerator proxy ok port=' + port);
        r = rr;
        viaLocalProxy = 'local:' + port;
      } else {
        console.log('[update] local accelerator proxy unavailable port=' + port + ' status=' + rr.status);
      }
    }
    if (r.status !== 200 || !r.body || typeof r.body !== 'object') {
      return { ok: false, available: false, current: version, latest: '', url: RELEASES,
               needAccelerator: true, viaLocalProxy };
    }
    const tag = String(r.body.tag_name || '').trim();
    const latest = parseVersion(tag) ? tag.replace(/^v/i, '') : '';
    const htmlUrl = String(r.body.html_url || '');
    const safeUrl = /^https:\/\/github\.com\/qcmtxr\/mate-tv-desktop\/releases\//i.test(htmlUrl) ? htmlUrl : RELEASES;
    return {
      ok: true,
      available: !!latest && newer(latest, version),
      current: version,
      latest: latest || version,
      url: safeUrl,
      viaLocalProxy,
    };
  });
  safeHandle('open-release-page', () => {
    shell.openExternal(RELEASES).catch(() => {});
    return true;
  });
}

module.exports = { createUpdate, parseVersion, newer };
