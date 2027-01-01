'use strict';
// QuickJS 宿主组合根：对应 Electron 版 main.js 的全部业务编排与安全校验，窗口/渲染层替换为 WebView2。

const R = (name) => __requireHost('./modules/' + name);
const {
  createConfig, SETTING_BOOL, SETTING_INT, SETTING_LIST,
  MAX_PATH_LEN, MAX_NAME_LEN,
  isStr, clampInt, stripCtrl, validPathList, sanitizePages, sanitizeHomeLayout,
  fullscreenOn: isFullscreen, currentSettings: buildSettings,
} = R('config');
const { createWin32 } = R('win32');
const { createMedia } = R('media');
const { createApps } = R('apps');
const { createSystem } = R('system');
const { createLyrics } = R('lyrics');
const { createHelper } = R('helper');
const { createUpdate } = R('update');

const N = globalThis.__native;
const APP_VERSION = '0.2.6';
const ALLOWED_URI_SCHEMES = ['ms-settings:'];
const ICON_SCHEME = 'matetv-icon';
const WALLPAPER_SCHEME = 'matetv-wallpaper';

const path = __requireHost('path');

// ---------- app 对象替身 ----------
const appState = { userData: N.getEnv('APPDATA') + '\\mate-tv-desktop' };
const app = {
  getPath(name) {
    if (name === 'appData') return N.getEnv('APPDATA');
    if (name === 'userData') return appState.userData;
    return '';
  },
  setPath(name, v) { if (name === 'userData') appState.userData = v; },
  getVersion: () => APP_VERSION,
  getName: () => 'mate-tv-desktop',
  getLoginItemSettings: () => ({ openAtLogin: N.getAutostart() }),
  setLoginItemSettings: (o) => { N.setAutostart(!!(o && o.openAtLogin)); },
  quit: () => quitApp(),
};

// ---------- 配置与窗口替身 ----------
const configStore = createConfig(app);
const { config, saveConfig } = configStore;
if ('notifications' in config || 'notifRead' in config) {
  delete config.notifications; delete config.notifRead; saveConfig();
}
const fullscreenOn = () => isFullscreen(config);
function taskbarBaseline(current) {
  if (typeof config.taskbarOriginalState !== 'number') {
    config.taskbarOriginalState = current;
    configStore.writeConfigNow();
  }
  return config.taskbarOriginalState;
}

const winListeners = new Map();
function onWin(ev, fn, once) {
  if (!winListeners.has(ev)) winListeners.set(ev, new Set());
  winListeners.get(ev).add(fn);
}
function emitWin(ev) {
  const s = winListeners.get(ev);
  if (!s) return;
  for (const fn of [...s]) { try { fn(); } catch (e) { console.error('[win] event cb error', ev, e.message); } }
}

const loadOnceListeners = [];
const loadPersistentListeners = new Set();
const webContents = {
  send(channel, payload) {
    try { N.postToWeb(JSON.stringify({ kind: 'event', channel, payload: payload === undefined ? null : payload })); }
    catch (e) { console.error('[webContents] serialize failed', channel, e.message); }
  },
  isLoading: () => N.isLoading(),
  isDestroyed: () => false,
  on(ev, fn) { if (ev === 'did-finish-load') loadPersistentListeners.add(fn); },
  once(ev, fn) { if (ev === 'did-finish-load') loadOnceListeners.push(fn); },
};

const win = {
  isDestroyed: () => false,
  isMinimized: () => N.isMinimized(),
  isVisible: () => N.isVisible(),
  isFocused: () => N.isFocused(),
  minimize: () => N.minimizeWindow(),
  restore: () => N.restoreWindowNoFocus(),
  show: () => N.showWindow(),
  focus: () => N.focusWindow(),
  on: onWin,
  once: onWin,
  webContents,
};

const win32 = createWin32({
  screen: null, getWindow: () => win, isFullscreen: fullscreenOn, getTaskbarBaseline: taskbarBaseline,
});
const { sendToBottom, fillScreen, displayInfo, setTaskbarAutoHide, resizeAll, applyFullscreen, activateRunningWindow } = win32;

// ---------- IPC 注册（主进程侧同样做来源与参数校验；来源已由 C++ 校验 https://matetv.local/ 主框架） ----------
const handlers = new Map();
function safeHandle(channel, handler) { handlers.set(channel, handler); }
const ALLOWED_URI_SCHEMES_LOCAL = ALLOWED_URI_SCHEMES;

safeHandle('get-display-info', () => displayInfo());

function currentSettings() {
  return buildSettings(config, app.getLoginItemSettings().openAtLogin);
}

// 关键开关：用户手动切换、低频、丢了会让下次启动状态错乱（毛玻璃/发光/歌词/时间天气/全屏）。
// 这类变更必须"改完即落盘"，不等 saveConfig 的合批窗口；列表、翻页、布局仍走防抖。
const CRITICAL_SETTINGS = new Set(['glass', 'darkGlass', 'glow', 'lyrics', 'showTimeWeather', 'fullscreen']);
// 仅测试用：置 1 时把关键开关退回旧的纯防抖路径，用来证明落盘时序测试确实能抓到丢失窗口
const FORCE_DEBOUNCE = N.getEnv('MATE_VERIFY_FORCE_DEBOUNCE') === '1';
let lastPersist = { critical: false, ok: true };
function persistSetting(key, prev) {
  if (CRITICAL_SETTINGS.has(key) && !FORCE_DEBOUNCE) {
    const ok = configStore.saveNow('setting:' + key);
    // 写失败：把内存值退回磁盘上仍然有效的旧值。否则内存是新值、磁盘是旧值，
    // 界面显示"已切换"而重启后弹回，等于给了虚假的成功反馈。
    if (!ok) { if (prev === undefined) delete config[key]; else config[key] = prev; }
    lastPersist = { critical: true, ok };
  } else { saveConfig(config); lastPersist = { critical: false, ok: true }; }
  return lastPersist.ok;
}

function setSetting(key, val) {
  if (SETTING_BOOL.has(key)) {
    if (typeof val !== 'boolean') return currentSettings();
    if (key === 'autostart') { app.setLoginItemSettings({ openAtLogin: val }); lastPersist = { critical: false, ok: true }; }
    else if (key === 'fullscreen') {
      const prev = config.fullscreen;
      config.fullscreen = val; delete config.hideTaskbar;
      persistSetting(key, prev);
      applyFullscreen(); // 失败已把 config.fullscreen 回滚，这里按旧值把窗口恢复原状
    } else {
      const prev = config[key];
      config[key] = val; persistSetting(key, prev);
    }
  } else if (SETTING_INT.has(key)) {
    const n = clampInt(val, 0, 1024);
    if (n === null) return currentSettings();
    const prev = config[key];
    config[key] = n;
    persistSetting(key, prev);
  } else if (SETTING_LIST.has(key)) {
    const list = validPathList(val);
    if (list === undefined) return currentSettings();
    const prev = config[key];
    config[key] = list;
    persistSetting(key, prev);
  } else if (key === 'homeLayout') {
    const layout = sanitizeHomeLayout(val);
    if (layout === null) return currentSettings();
    const prev = config.homeLayout;
    config.homeLayout = layout;
    persistSetting(key, prev);
  } else {
    return currentSettings();
  }
  if (key === 'lastPage') return currentSettings();
  const s = currentSettings();
  // 关键开关没真正写到磁盘时，返回值必须能看出失败（失败本身已在 [config] save failed 留日志）
  if (lastPersist.critical && !lastPersist.ok) {
    const st = configStore.lastSave();
    s.saved = false;
    s.saveError = (st && st.error) || 'save failed';
  }
  win.webContents.send('settings-changed', s);
  return s;
}
safeHandle('get-settings', currentSettings);
safeHandle('set-setting', (_e, key, val) => setSetting(key, val));

// ---------- 内置壁纸 ----------
const WALLPAPER_PRESETS = [
  { id: 'ridge-dusk', name: '暮色山脊', file: 'ridge-dusk.jpg' },
  { id: 'alpine-river', name: '冰川河谷', file: 'alpine-river.jpg' },
  { id: 'huizhou-village', name: '徽州秋色', file: 'huizhou-village.jpg' },
];
const fsMod = __requireHost('fs');
const presetWallpaperDir = () => path.join(app.getPath('userData'), 'wallpapers');
const presetPath = (p) => path.join(presetWallpaperDir(), p.file);
const APP_ROOT_FS = (globalThis.__appRoot || '.').replace(/\//g, '\\');
function installPresetWallpapers() {
  const src = path.join(APP_ROOT_FS, 'assets', 'wallpapers');
  const dst = presetWallpaperDir();
  try { fsMod.mkdirSync(dst, { recursive: true }); } catch (e) { console.error('[wallpaper] preset dir failed', e.message); return; }
  // 启动关键路径上只拷"当前要用的那一张"：其余预设在用户第一次打开壁纸列表时按需补齐。
  // 原实现无条件全拷 5 张（~10MB），实测占首启同步段 20~40ms，而启动只需要默认那一张。
  const def = WALLPAPER_PRESETS[0];
  const defTarget = path.join(dst, def.file);
  if (!fsMod.existsSync(defTarget)) {
    try { fsMod.copyFileSync(path.join(src, def.file), defTarget); }
    catch (e) { console.warn('[wallpaper] preset copy failed', def.id, e.message); }
  }
  if (!process.env.SMOKE_TEST && !config.wallpaper) {
    if (fsMod.existsSync(defTarget)) { config.wallpaper = defTarget; saveConfig(config); }
  }
}
// 其余预设按需补齐：调用方保证"先拷后用"（壁纸列表 / 选中预设），
// 这样启动路径上不再为暂时用不到的壁纸付拷贝成本。
function ensurePresetWallpapers() {
  const src = path.join(APP_ROOT_FS, 'assets', 'wallpapers');
  const dst = presetWallpaperDir();
  for (const p of WALLPAPER_PRESETS) {
    const target = path.join(dst, p.file);
    if (fsMod.existsSync(target)) continue;
    try { fsMod.copyFileSync(path.join(src, p.file), target); }
    catch (e) { console.warn('[wallpaper] preset copy failed', p.id, e.message); }
  }
}
safeHandle('get-wallpaper-presets', () => { ensurePresetWallpapers(); return WALLPAPER_PRESETS.map((p) => {
  const pth = presetPath(p);
  if (!fsMod.existsSync(pth)) return null;
  const st = fsMod.statSync(pth);
  return { id: p.id, name: p.name, path: pth, url: `${WALLPAPER_SCHEME}://wp/?p=${encodeURIComponent(pth)}&v=${st.mtimeMs}` };
}).filter(Boolean); });
safeHandle('set-wallpaper-preset', (_e, id) => {
  const p = WALLPAPER_PRESETS.find((x) => x.id === id);
  if (!p) return false;
  ensurePresetWallpapers();
  const pth = presetPath(p);
  if (!fsMod.existsSync(pth)) return false;
  config.wallpaper = pth;
  saveConfig(config);
  win.webContents.send('wallpaper-changed', pth);
  return true;
});
safeHandle('clear-wallpaper', () => {
  const first = presetPath(WALLPAPER_PRESETS[0]);
  if (fsMod.existsSync(first)) config.wallpaper = first;
  else delete config.wallpaper;
  saveConfig(config);
  win.webContents.send('wallpaper-changed', config.wallpaper || null);
});
safeHandle('show-original-desktop', () => { win.minimize(); });
safeHandle('quit', () => { setTimeout(() => quitApp(), 30); });
safeHandle('pick-wallpaper', async () => {
  const chosen = N.pickWallpaperDialog();
  if (chosen) {
    config.wallpaper = chosen;
    saveConfig(config);
    win.webContents.send('wallpaper-changed', chosen);
  }
});
// ---------- 渲染层外网代理（网络层重做）：渲染层自身离线（CSP connect-src 'none'），
// 天气/定位等只读 JSON 请求经白名单交给宿主 WinHTTP 直连（NO_PROXY，不走系统代理）。 ----------
const RENDERER_HTTP_HOSTS = new Set(['api.open-meteo.com', 'api.bigdatacloud.net', 'get.geojs.io', 'api.ipapi.is']);
safeHandle('http-get', async (_e, url, timeoutMs) => {
  if (typeof url !== 'string' || url.length > 512) return { ok: false, status: 0, body: '', error: 'bad url' };
  const m = /^https:\/\/([a-z0-9.-]+)(?:[/?#][^\s]*)?$/i.exec(url);
  if (!m || !RENDERER_HTTP_HOSTS.has(m[1].toLowerCase())) {
    console.warn('[net] blocked renderer url: ' + String(url).slice(0, 120));
    return { ok: false, status: 0, body: '', error: 'blocked' };
  }
  const t = Math.max(1000, Math.min(10000, Number(timeoutMs) || 8000));
  try {
    const r = await N.httpGet(url, 'Accept: application/json\r\nUser-Agent: MateTV-Desktop/' + APP_VERSION, t, 256 * 1024, '');
    return { ok: r.status === 200, status: r.status, body: r.body || '' };
  } catch (err) {
    console.warn('[net] http-get failed: ' + (err && err.message));
    return { ok: false, status: 0, body: '', error: 'network' };
  }
});
safeHandle('get-config', () => config);
// 首屏阶段上报：宿主据此提前显示窗口并记录启动时间线（只接受已知阶段名）
safeHandle('boot-stage', (_e, stage, detail) => {
  const name = typeof stage === 'string' ? stage : '';
  if (name !== 'skeleton' && name !== 'interactive' && name !== 'full') return false;
  if (detail && typeof detail === 'object') {
    // 渲染层的时间点是相对 navigationStart 的毫秒；这里只做原样记录，不参与判断
    try { console.log('[boot-render] ' + name + ' ' + JSON.stringify(detail)); } catch (_) {}
  }
  N.bootStage(name);
  return true;
});
// 渲染层错误上报（renderer/js/errors.js 的全局 error 监听）：渲染层没有自己的日志通道，
// 没有这一行，app.js 顶层求值抛异常时外部只能看到"页面没起来"。只记文本，截断防刷屏。
safeHandle('renderer-log', (_e, text) => {
  console.error('[renderer] ' + (typeof text === 'string' ? text : String(text)).slice(0, 300));
  return true;
});
safeHandle('set-pages', (_e, pages) => {
  const list = sanitizePages(pages);
  if (list === null) return;
  config.pages = list;
  saveConfig(config);
});
safeHandle('edit-action', () => {}); // bridge.js 本地处理

// ---------- 应用扫描与图标 ----------
const apps = createApps({ app, getWindow: () => win, getSmoke: () => null, safeHandle, iconScheme: ICON_SCHEME, flushPending: () => { configStore.flushIfDue(); } });

safeHandle('launch-app', async (_e, appPath, name) => {
  if (!isStr(appPath) || !appPath) return false;
  const isDrivePath = /^[a-zA-Z]:[\\/]/.test(appPath);
  if (!isDrivePath) {
    const scheme = appPath.match(/^([a-z][a-z0-9+.-]+:)/i);
    if (scheme) {
      if (!ALLOWED_URI_SCHEMES_LOCAL.includes(appPath.slice(0, scheme[1].length).toLowerCase())) {
        console.warn('[ipc] blocked uri scheme: ' + scheme[1]);
        return false;
      }
      return N.shellOpen(appPath) ? true : 'open failed';
    }
  }
  const hit = apps.scanApps().some((a) => a.path.toLowerCase() === appPath.toLowerCase());
  if (!hit) { console.warn('[ipc] blocked path not in app scan: ' + appPath.slice(0, 120)); return false; }
  const launchTarget = apps.launchTargetOf(appPath);
  const activated = launchTarget && activateRunningWindow(launchTarget);
  setTimeout(sendToBottom, 500);
  if (activated) return '';
  return N.shellOpen(appPath) ? '' : 'open failed';
});
safeHandle('open-music', () => { N.openMusicFolder(); });
safeHandle('get-device-info', () => ({ hostname: N.hostname(), username: N.username() }));
safeHandle('get-version', () => APP_VERSION);

const helper = createHelper({ appRoot: APP_ROOT_FS });
const system = createSystem({ getWindow: () => win, safeHandle, helper });
const media = createMedia({ getWindow: () => win, safeHandle, pngEncode: apps.pngEncode, helper });
createLyrics({ safeHandle, getConfig: () => config, version: APP_VERSION });
createUpdate({ safeHandle, version: APP_VERSION, getSmoke: () => null });

// ---------- 使用历史 ----------
const isScheme = (p) => /^[a-z][a-z0-9+.-]+:/i.test(p);
if (config.usage) {
  for (const k of Object.keys(config.usage)) if (isScheme(k)) delete config.usage[k];
  saveConfig(config);
}
if ((!config.usage || !Object.keys(config.usage).length) && config.recent && config.recent.length) {
  config.usage = config.usage || {};
  for (const r of config.recent) if (!isScheme(r.path) && !config.usage[r.path]) config.usage[r.path] = { name: r.name, count: 1, ts: 0 };
  saveConfig(config);
}
if (config.recent) { delete config.recent; saveConfig(config); }
safeHandle('record-usage', (_e, u) => {
  if (!u || typeof u !== 'object') return;
  const p = u.path, n = u.name;
  if (!isStr(p) || !p || p.length > MAX_PATH_LEN) return;
  if (isScheme(p)) return;
  const name = isStr(n) ? stripCtrl(n).slice(0, MAX_NAME_LEN) : '';
  config.usage = config.usage || {};
  const prev = config.usage[p];
  config.usage[p] = { name: name || (prev ? prev.name : ''), count: (prev ? prev.count : 0) + 1, ts: Date.now() };
  saveConfig(config);
  win.webContents.send('usage-changed');
});
safeHandle('get-usage', () => Object.entries(config.usage || {})
  .map(([p, u]) => ({ path: p, ...u }))
  .sort((a, b) => b.ts - a.ts)
  .slice(0, 12));
safeHandle('remove-usage', (_e, p) => {
  if (config.usage && config.usage[p]) { delete config.usage[p]; saveConfig(config); win.webContents.send('usage-changed'); }
});

function wallpaperMeta() {
  if (!config.wallpaper || !fsMod.existsSync(config.wallpaper)) return null;
  let st;
  try { st = fsMod.statSync(config.wallpaper); } catch { return null; }
  const ext = path.extname(config.wallpaper).toLowerCase();
  return {
    url: `${WALLPAPER_SCHEME}://wp/?p=${encodeURIComponent(config.wallpaper)}&v=${st.mtimeMs}`,
    isVideo: ext === '.mp4' || ext === '.webm',
  };
}
safeHandle('get-wallpaper-data', wallpaperMeta);

// ---------- 自定义协议资源策略（供 C++ WebResourceRequested 同步查询） ----------
function normPathLower(p) { return String(p || '').replace(/\//g, '\\').toLowerCase(); }
function mimeForFile(p) {
  const ext = path.extname(p).toLowerCase();
  if (ext === '.jpg' || ext === '.jpeg') return 'image/jpeg';
  if (ext === '.png') return 'image/png';
  if (ext === '.webp') return 'image/webp';
  if (ext === '.gif') return 'image/gif';
  if (ext === '.mp4') return 'video/mp4';
  if (ext === '.webm') return 'video/webm';
  return 'application/octet-stream';
}
globalThis.__resourcePath = (kind, p) => {
  if (kind === 1) {
    if (!p) return { reason: 'forbidden' };
    const allowed = new Set([config.wallpaper, ...WALLPAPER_PRESETS.map(presetPath)].filter(Boolean).map(normPathLower));
    if (!allowed.has(normPathLower(p))) return { reason: 'forbidden' };
    if (!fsMod.existsSync(p)) return { reason: 'notfound' };
    return { file: p, contentType: mimeForFile(p) };
  }
  const cache = apps.iconCache;
  if (!cache || !cache.allowed.has(String(p).toLowerCase())) return { reason: 'forbidden' };
  const f = path.join(cache.dir, cache.idOf(p) + '.png');
  if (!fsMod.existsSync(f)) return { reason: 'notfound' };
  return { file: f, contentType: 'image/png' };
};

// ---------- 消息桥、窗口事件、托盘与热键回调 ----------
globalThis.__onWebMessage = (jsonText) => {
  let msg;
  try { msg = JSON.parse(jsonText); } catch { return; }
  if (!msg || msg.kind !== 'invoke') return;
  const fn = handlers.get(msg.channel);
  const id = msg.id;
  const reply = (val) => {
    try { N.postToWeb(JSON.stringify({ kind: 'reply', id, result: val === undefined ? null : val })); } catch {}
  };
  if (!fn) { reply(null); return; }
  const args = Array.isArray(msg.args) ? msg.args : [];
  Promise.resolve()
    .then(() => fn({ sender: webContents, senderFrame: { url: 'https://matetv.local/index.html' } }, ...args))
    .then((res) => reply(res === undefined ? null : res), (err) => {
      console.error('[ipc] handler error ' + msg.channel + ': ' + (err && (err.stack || err.message) || err));
      reply(null);
    });
};

globalThis.__onNavigationCompleted = () => {
  for (const fn of [...loadPersistentListeners]) { try { fn(); } catch {} }
  while (loadOnceListeners.length) { const fn = loadOnceListeners.shift(); try { fn(); } catch {} }
  // 页面重载后补发宿主已持有的运行状态：渲染层在加载期间无法接收推送，
  // 而恢复后的页面不应依赖"下一次状态变化"才显示音乐卡片。
  try { media.replay(); } catch (err) { console.error('[webview] media replay failed: ' + (err && err.message)); }
};
globalThis.__onPageLoadFailed = (code) => { console.error('[webview] page load failed ' + code); };
globalThis.__onWindowEvent = (ev) => {
  if (ev === 'focus' || ev === 'blur') {
    sendToBottom();
    emitWin(ev);
  } else if (ev === 'show') {
    emitWin('show');
  } else if (ev === 'display-change' || ev === 'resume') {
    resizeAll();
  }
};
globalThis.__onHotkey = (idStr) => {
  if (idStr === '1') {
    win.restore(); win.show(); win.focus(); sendToBottom();
  } else if (idStr === '2') {
    if (win.isMinimized() || !win.isVisible()) { win.restore(); win.show(); sendToBottom(); }
    else win.minimize();
  }
};

let trayOpenFlag = false;
globalThis.__onTrayClick = (msgCode) => {
  if (msgCode === 'right') { // 右键打开菜单
    const s = currentSettings();
    const items = [
      { label: '显示 MateTV 桌面' },
      { label: 'MateTV 设置' },
      { label: '显示原桌面 (Win+D)' },
      { label: '选择壁纸…' },
      { label: '毛玻璃高斯模糊', checked: !!s.glass },
      { label: '开机自启', checked: !!s.autostart },
      { sep: true },
      { label: '重新启动界面' },
      { label: '退出' },
    ];
    const sel = N.trayPopup(items);
    if (sel === 0) { win.restore(); win.show(); sendToBottom(); }
    else if (sel === 1) { win.restore(); win.show(); setTimeout(() => win.webContents.send('open-settings'), 120); }
    else if (sel === 2) { win.minimize(); }
    else if (sel === 3) { handlers.get('pick-wallpaper')({}); }
    else if (sel === 4) { setSetting('glass', !s.glass); }
    else if (sel === 5) { setSetting('autostart', !s.autostart); }
    // 界面进程故障后唯一的自助恢复入口：不依赖 WebView，界面不可用时菜单仍然可用
    else if (sel === 7) { try { N.retryWebView(); } catch (e) { console.error('[recovery] retryWebView failed', e && e.message); } }
    else if (sel === 8) { quitApp(); }
  } else if (msgCode === 'left') { // 左键：显示桌面
    win.restore(); win.show(); sendToBottom();
  }
};

let cleaned = false;
function cleanupOnce() {
  if (cleaned) return;
  cleaned = true;
  console.log('[cleanup] system.kill');
  try { system.kill(); } catch (e) { console.error('[cleanup] system.kill failed', e && e.message); }
  console.log('[cleanup] media.kill');
  try { media.kill(); } catch (e) { console.error('[cleanup] media.kill failed', e && e.message); }
  console.log('[cleanup] helper.kill');
  try { helper.kill(); } catch (e) { console.error('[cleanup] helper.kill failed', e && e.message); }
  console.log('[cleanup] taskbar');
  try { setTaskbarAutoHide(false); } catch (e) { console.error('[cleanup] taskbar failed', e && e.message); }
  console.log('[cleanup] flush');
  try { configStore.flush(); } catch (e) { console.error('[cleanup] flush failed', e && e.message); }
  console.log('[cleanup] done');
}
function quitApp() {
  cleanupOnce();
  N.quitNow();
}
globalThis.__onShutdown = () => cleanupOnce();

// ---------- 启动 ----------
globalThis.__startHostApp = () => {
  // 同步段耗时（相对本函数起点）。这段代码在 runMessageLoop 之前同步执行，
  // 耗时越长，WebView2 的 env/controller 就绪回调就被派发得越晚——是启动盲区的主嫌疑。
  // 用 host_ 前缀与宿主侧 [boot] 行区分：这里的数字是"相对本段起点"，不是相对进程入口。
  const hostT0 = Date.now();
  const lap = (name) => console.log('[boot] host_' + name + ' +' + (Date.now() - hostT0) + 'ms');
  lap('begin');
  // 测试探针：宿主侧定点写设置（不经渲染层），用来判定"设置已生效、但落盘是否已经完成"。
  // 格式 "key=val@ms;key=val@ms"，@ms 相对启动；不带 @ms 立即写。
  // 每次写完打 [probe] setting applied，测试脚本据此在生效瞬间杀进程，验证落盘时序。
  const probeCmd = N.getEnv('MATE_VERIFY_SETTING_CMD') || '';
  if (probeCmd) {
    // 按 key 的真实类型解析；非法输入必须拒绝并报错，不能静默当作 false/0
    // （"lyrics=abc" 被当成关闭歌词，会让探针得出与实际不符的结论）
    const parseVal = (key, raw) => {
      if (SETTING_BOOL.has(key)) {
        if (raw === '1' || raw === 'true') return { ok: true, v: true };
        if (raw === '0' || raw === 'false') return { ok: true, v: false };
        return { ok: false, err: 'expect bool (0|1|true|false), got "' + raw + '"' };
      }
      if (SETTING_INT.has(key)) {
        return /^-?\d+$/.test(raw)
          ? { ok: true, v: parseInt(raw, 10) }
          : { ok: false, err: 'expect integer, got "' + raw + '"' };
      }
      return { ok: true, v: raw };
    };
    for (const part of probeCmd.split(';')) {
      const seg = part.trim();
      if (!seg) continue;
      const at = seg.lastIndexOf('@');
      const body = at > 0 ? seg.slice(0, at) : seg;
      const delay = at > 0 ? parseInt(seg.slice(at + 1), 10) : 0;
      const eq = body.indexOf('=');
      if (eq <= 0) continue;
      const k = body.slice(0, eq);
      const parsed = parseVal(k, body.slice(eq + 1));
      const run = () => {
        if (!parsed.ok) {
          console.error('[probe] setting rejected key=' + k + ' reason=' + parsed.err);
          return;
        }
        try {
          const s = setSetting(k, parsed.v);
          const mode = (CRITICAL_SETTINGS.has(k) && !FORCE_DEBOUNCE) ? 'now' : 'deferred';
          console.log('[probe] setting applied key=' + k + ' mode=' + mode + ' wrote=' + (s && s.saved === false ? 0 : 1));
        } catch (e) { console.error('[probe] setting cmd failed ' + k + ': ' + (e && e.message)); }
      };
      if (delay > 0) setTimeout(run, delay); else run();
    }
  }
  lap('probe_done');
  installPresetWallpapers();
  lap('presets_done');
  if (process.env.SMOKE_TEST && process.env.SMOKE_KEEP_GLASS !== '1') { config.glass = false; config.darkGlass = false; }
  if (process.env.SMOKE_TEST) config.fullscreen = false;
  if (fullscreenOn()) setTaskbarAutoHide(true);
  lap('taskbar_done');
  applyFullscreen();
  lap('fullscreen_done');
  // scanApps 是同步的：全量枚举开始菜单快捷方式 + 3 个 Uninstall 注册表根，期间消息循环停摆
  const scanned = apps.scanApps();
  lap('scan_apps_done');
  // 图标提取放到页面导航完成后再启动：__startHostApp 在 WebView2 controller 创建与消息循环之前同步执行，
  // 冷缓存/图标版本升级时旧目录清理 + 批量解码会把 controller_ready 和 nav_done 一起拖慢数秒。
  // 4s 定时器兜底：导航失败也能保证图标提取启动；两者只触发一次。
  let iconsExtractStarted = false;
  const startExtractIcons = () => {
    if (iconsExtractStarted) return;
    iconsExtractStarted = true;
    apps.extractIcons(scanned).then(() => {
      console.log('[host] icon extraction finished');
    }).catch((e) => {
      console.error('[icons] extract crashed:', e && e.message);
      apps.abortIcons();
    });
  };
  win.webContents.once('did-finish-load', startExtractIcons);
  setTimeout(startExtractIcons, 4000);
  system.bindWindow(win);
  media.start();
  lap('end');
  console.log('[host] MateTV C++20 host started; apps ready');
  // 测试探针：MATE_VERIFY_UPDATE_CMD=1 时启动后触发一次检查更新，把结果写入日志
  if (N.getEnv('MATE_VERIFY_UPDATE_CMD') === '1') {
    setTimeout(() => {
      try {
        Promise.resolve(handlers.get('check-update')({ sender: webContents, senderFrame: { url: 'https://matetv.local/index.html' } }))
          .then((r) => console.log('[probe] update ' + JSON.stringify(r)))
          .catch((e) => console.error('[probe] update failed ' + (e && e.message)));
      } catch (e) { console.error('[probe] update failed ' + (e && e.message)); }
    }, 1500);
  }
};
