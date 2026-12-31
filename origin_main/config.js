'use strict';
// 主进程配置模块：userData 定位、配置读取、原子写入、关键项立即落盘 / 高频项防抖、设置默认值与入参校验。
// 只依赖注入的 app 与 fs/path；不直接 require('electron')，便于组合根按生命周期初始化。
const path = require('path');
const fs = require('fs');

// 高频项（翻页、应用列表、布局）的合批窗口：连续翻页只写一次盘。
// 关键开关不走这个窗口，见 createConfig 内的 saveNow。
const SAVE_DEBOUNCE_MS = 150;

const MAX_PATH_LEN = 1024, MAX_NAME_LEN = 256, MAX_PAGES = 24, MAX_PAGE_APPS = 64;
const SETTING_BOOL = new Set(['fullscreen', 'glass', 'glow', 'autostart', 'lyrics', 'showTimeWeather', 'darkGlass']);
const SETTING_INT = new Set(['lastPage']);
const SETTING_LIST = new Set(['removedCards', 'dockApps', 'folderApps', 'videoApps', 'musicApps']);
const SETTING_DEFAULTS = { glass: true, glow: true, fullscreen: true, lyrics: true, showTimeWeather: true, darkGlass: true };

const isStr = (v) => typeof v === 'string';
const clampInt = (v, lo, hi) => (typeof v === 'number' && Number.isFinite(v)) ? Math.max(lo, Math.min(hi, Math.round(v))) : null;
const stripCtrl = (s) => s.replace(/[\u0000-\u001f\u007f]/g, '').trim();

// 字符串数组或 null；非法返回 undefined（调用方忽略该设置）
function validPathList(v) {
  if (v === null) return null;
  if (!Array.isArray(v) || v.length > 64) return undefined;
  const out = [];
  for (const p of v) {
    if (!isStr(p) || !p || p.length > MAX_PATH_LEN) return undefined;
    out.push(p);
  }
  return out;
}

// 首页 bento 栅格：4 列（单列 238×238，音乐卡占 2 列 = 502）。卡片注册表目前含 music 与 folder 两类，
// folder 实例按 zone 绑定既有应用列表（video → videoApps/影视，folder → folderApps/常用）。
const HOME_LAYOUT_MAX = 4;
const DEFAULT_HOME_LAYOUT = Object.freeze([
  Object.freeze({ id: 'music', type: 'music', span: 2 }),
  Object.freeze({ id: 'video', type: 'folder', span: 1, title: '影视', zone: 'video', cols: 3 }),
  Object.freeze({ id: 'folder', type: 'folder', span: 1, title: '常用', zone: 'folder', cols: 3 }),
]);
function homeDefaultLayout() {
  return DEFAULT_HOME_LAYOUT.map((c) => ({ ...c }));
}
// 首页卡片布局：严格白名单；非法整体忽略（返回 null），不覆盖已有布局
function sanitizeHomeLayout(v) {
  if (!Array.isArray(v) || v.length < 1 || v.length > HOME_LAYOUT_MAX) return null;
  const out = [], ids = new Set(), zones = new Set();
  let spanSum = 0;
  for (const raw of v) {
    if (!raw || typeof raw !== 'object' || Array.isArray(raw) || !isStr(raw.type)) return null;
    if (raw.type === 'music') {
      if (raw.id !== 'music' || ids.has('music')) return null;
      ids.add('music'); out.push({ id: 'music', type: 'music', span: 2 }); spanSum += 2;
    } else if (raw.type === 'folder') {
      if (raw.span !== undefined && raw.span !== 1) return null;
      const zone = raw.zone;
      if (zone !== 'video' && zone !== 'folder') return null;
      if (zones.has(zone)) return null;
      zones.add(zone);
      const id = isStr(raw.id) && /^[a-z0-9_-]{1,24}$/.test(raw.id) ? raw.id : zone;
      if (ids.has(id)) return null;
      ids.add(id);
      const defTitle = zone === 'video' ? '影视' : '常用';
      const title = isStr(raw.title) ? (stripCtrl(raw.title).slice(0, 12) || defTitle) : defTitle;
      // 两类文件夹卡统一 3×3（54px 图标）；cols 保留在配置结构中，渲染层按 zone 取应用列表。
      out.push({ id, type: 'folder', span: 1, title, zone, cols: 3 }); spanSum += 1;
    } else {
      return null; // 未知卡片类型：忽略整次提交，避免写坏布局
    }
  }
  if (spanSum > 4) return null;
  return out;
}
// 启动迁移：优先使用有效 homeLayout；缺失时按默认布局套用旧 removedCards（wide → video）
function normalizeHomeLayout(config) {
  const ok = sanitizeHomeLayout(config && config.homeLayout);
  if (ok) return ok;
  const removed = new Set(Array.isArray(config && config.removedCards) ? config.removedCards : []);
  const legacyKey = { music: 'music', video: 'wide', folder: 'folder' };
  const list = DEFAULT_HOME_LAYOUT.filter((c) => !removed.has(legacyKey[c.id])).map((c) => ({ ...c }));
  return sanitizeHomeLayout(list) || homeDefaultLayout();
}

// 拓展页：只保留已知字段，限制页数与字符串长度；非法返回 null（调用方忽略）
function sanitizePages(pages) {
  if (!Array.isArray(pages) || pages.length > MAX_PAGES) return null;
  const out = [];
  for (const p of pages) {
    if (!p || typeof p !== 'object' || Array.isArray(p)) return null;
    const o = {};
    if (isStr(p.id)) o.id = p.id.slice(0, 64);
    if (isStr(p.name)) o.name = stripCtrl(p.name).slice(0, MAX_NAME_LEN);
    if (p.apps !== undefined) {
      if (!Array.isArray(p.apps) || p.apps.length > MAX_PAGE_APPS) return null;
      const apps = [];
      for (const a of p.apps) {
        if (!isStr(a) || !a || a.length > MAX_PATH_LEN) return null;
        apps.push(a);
      }
      o.apps = apps;
    }
    out.push(o);
  }
  return out;
}

// 全屏模式：铺满整屏（覆盖任务栏区域）+ 任务栏自动隐藏（鼠标移到底边可唤出）。默认开启；兼容旧配置键 hideTaskbar
function fullscreenOn(config) {
  if (typeof config.fullscreen === 'boolean') return config.fullscreen;
  if (typeof config.hideTaskbar === 'boolean') return config.hideTaskbar;
  return SETTING_DEFAULTS.fullscreen;
}

// 设置面板/托盘读取的默认值视图；autostart 由调用方从系统登录项读取
function currentSettings(config, autostart) {
  return {
    glass: config.glass !== false,     // 默认开毛玻璃；仅用户显式关闭(false)才关
    darkGlass: config.darkGlass !== false, // 玻璃基材默认深墨折射玻璃(E)；显式 false 回落奶白
    glow: config.glow !== false,
    autostart: !!autostart,
    fullscreen: fullscreenOn(config),
    wallpaper: config.wallpaper || null,
    pages: config.pages || [],
    homeLayout: Array.isArray(config.homeLayout) ? config.homeLayout : homeDefaultLayout(),
    removedCards: config.removedCards || [],
    lastPage: config.lastPage || 0,
    dockApps: config.dockApps || null,
    folderApps: config.folderApps || null,
    videoApps: config.videoApps || null,
    musicApps: config.musicApps || null,
    lyrics: config.lyrics !== false, // 歌词匹配（联网 LRCLIB）默认开启，设置面板可关闭
    showTimeWeather: config.showTimeWeather !== false, // 左上时间天气胶囊（长按/右键可删除，恢复全部可找回）
  };
}

function createConfig(app, env = process.env) {
  // 开发态与打包态共用同一 userData；自检可通过 SMOKE_USERDATA 指定独立目录：
  // 不打扰正在运行的真实实例，也不读写真实配置与图标缓存
  // SMOKE_USERDATA 始终只用于自检/隔离运行（不依赖 SMOKE_TEST，方便以真实模式复现）
  if (env.SMOKE_USERDATA) app.setPath('userData', env.SMOKE_USERDATA);
  else app.setPath('userData', path.join(app.getPath('appData'), 'mate-tv-desktop'));
  const configPath = path.join(app.getPath('userData'), 'config.json');

  // 读取现有配置。三种失败要区别对待：
// ① 文件不存在 —— 首次启动，正常回落默认值，不报错；
// ② 读取失败（权限/占用）—— 记日志后回落默认值，但**不隔离文件**（文件本身可能是好的）；
// ③ 内容不可解析或不是对象 —— 先把原文件隔离到 config.json.broken-<时间戳>，再回落默认值。
//    不能像以前那样直接 catch 成 {}：下一次任意写入就会用默认值盖掉原始内容，用户配置永久丢失且无痕迹。
  function loadConfig() {
    let raw;
    try { raw = fs.readFileSync(configPath, 'utf8'); }
    catch (e) {
      if (!(e && e.code === 'ENOENT')) {
        console.error('[config] load read failed path=' + configPath + ' err=' + ((e && (e.message || e)) || 'unknown'));
      }
      return {};
    }
    let parsed;
    try { parsed = JSON.parse(raw); }
    catch (e) {
      quarantineBroken('parse: ' + ((e && e.message) || 'invalid json'), raw);
      return {};
    }
    if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) {
      quarantineBroken('not an object: ' + (parsed === null ? 'null' : (Array.isArray(parsed) ? 'array' : typeof parsed)), raw);
      return {};
    }
    return parsed;
  }
  // 隔离不可解析的配置：原样保留内容（便于事后恢复），再让默认值走正常写入路径
  function quarantineBroken(reason, raw) {
    const stamp = new Date().toISOString().replace(/[:.]/g, '-');
    const brokenPath = configPath + '.broken-' + stamp;
    try {
      fs.renameSync(configPath, brokenPath);
      console.error('[config] load failed path=' + configPath + ' reason=' + reason + ' bytes=' + raw.length + ' quarantined=' + brokenPath);
    } catch (e) {
      // 隔离失败也必须留痕：此时不能装作正常，下一次写入会覆盖原始内容
      console.error('[config] load failed path=' + configPath + ' reason=' + reason + ' bytes=' + raw.length + ' quarantine failed: ' + ((e && (e.message || e)) || 'unknown'));
    }
  }
  const config = loadConfig();
  config.homeLayout = normalizeHomeLayout(config);
  // ---------- 落盘策略 ----------
  // 1) writeAtomic 是唯一写入口：先序列化 live config（一定是最新值），写临时文件，再原子替换。
  //    rename 走 MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH)：中途被强杀不会留下半截 config.json，
  //    要么是旧的完整文件，要么是新的完整文件。
  // 2) 关键开关（用户手动点的低频布尔）走 saveNow：同步写完才返回，不等防抖 —— 改完立刻强杀也不丢。
  // 3) 高频项（翻页/使用记录/列表/布局）走 saveConfig：SAVE_DEBOUNCE_MS 合批，避免翻页时连续写盘。
  // 4) 是否还有未落盘变更看 dirty，不看定时器是否存在：关键项写失败会把被取消的合批任务重新排队，
  //    退出前的 flush 也按 dirty 兜底，避免"定时器没了就当没有待写数据"。
  // 串行化：QuickJS 单线程 + 同步文件 API，任意时刻只有一次写在执行；每次写都重新序列化 live config，
  // 后写的一定不旧于先写，不存在"旧快照覆盖新快照"。
  const tmpPath = configPath + '.tmp';
  let saveTimer = null;
  let pendingSince = 0; // 当前合批任务的起始时刻，flushIfDue 据此保证不早于防抖窗口落盘
  // dirty = 内存里有尚未确认落盘的变更。不能只看 saveTimer 判断有没有待写数据：
  // saveNow 会先 clearTimeout 再同步写，若这次写失败，定时器已经没了，但内存里其他变更
  // （例如刚翻过的 lastPage）还在，必须靠 dirty 记住，交给下一次写入或退出前的 flush。
  let dirty = false;
  let writeSeq = 0;
  let lastSave = { ok: true, error: '', seq: 0, reason: 'init' };
  // 写失败必须留痕：console.error 由宿主桥接成 native-host.log 的 [js:error] 行。
  // 不允许"没写进磁盘"在界面上表现为"已保存"。
  function markSaveFailed(reason, stage, err) {
    const msg = (err && (err.message || err)) || 'unknown';
    lastSave = { ok: false, error: stage + ': ' + msg, seq: writeSeq, reason };
    console.error('[config] save failed reason=' + reason + ' stage=' + stage + ' path=' + configPath + ' err=' + msg);
  }
  function writeAtomic(reason) {
    const seq = ++writeSeq;
    let text;
    try { text = JSON.stringify(config, null, 2); }
    catch (e) { dirty = true; markSaveFailed(reason, 'serialize', e); return false; }
    try {
      fs.writeFileSync(tmpPath, text);
      fs.renameSync(tmpPath, configPath); // 覆盖已有文件：REPLACE_EXISTING
    } catch (e) {
      try { fs.rmSync(tmpPath); } catch { /* 临时文件清理失败不改变本次判定 */ }
      dirty = true;
      markSaveFailed(reason, 'write', e);
      return false;
    }
    dirty = false;
    lastSave = { ok: true, error: '', seq, reason };
    console.log('[config] save ok seq=' + seq + ' reason=' + reason);
    return true;
  }
  // 上次异常退出可能把 config.json.tmp 留在写与替换之间；启动时清掉，避免长期累积
  try { if (fs.existsSync(tmpPath)) fs.rmSync(tmpPath); } catch { /* 清理失败不影响启动 */ }
  const writeConfigNow = (reason) => writeAtomic(reason || 'direct');
  function saveConfig() { // 高频项：合批；调用方可继续传 config 作占位实参，函数不再声明形参
    dirty = true;
    if (saveTimer) return;
    pendingSince = Date.now();
    saveTimer = setTimeout(() => { saveTimer = null; writeAtomic('debounced'); }, SAVE_DEBOUNCE_MS);
  }
  // 长同步段（如冷缓存图标提取整批阻塞主线程 >500ms）里定时器无法触发：
  // 由调用方在同步循环里周期性调用本函数补写。仍遵守 SAVE_DEBOUNCE_MS 窗口，
  // 不会把防抖变成立即写（测试 neg 的防抖语义保持不变）；没有待写数据时零开销。
  function flushIfDue() {
    if (!dirty) return true;
    if (saveTimer && Date.now() - pendingSince < SAVE_DEBOUNCE_MS) return true;
    if (saveTimer) { clearTimeout(saveTimer); saveTimer = null; }
    return writeAtomic('flush');
  }
  // 关键项：立即同步落盘，返回是否真的写到了磁盘上。
  // 这次写会 clearTimeout 掉还在排队的合批任务；若它失败了，那个任务必须重新排队，
  // 否则一次关键项写入失败会连带丢掉另一项变更（例如刚翻过的 lastPage）的唯一落盘机会。
  function saveNow(reason) {
    const hadPending = !!saveTimer;
    if (saveTimer) { clearTimeout(saveTimer); saveTimer = null; }
    const ok = writeAtomic(reason || 'sync');
    if (!ok && hadPending) saveConfig();
    return ok;
  }
  // 退出/清理前的最后一次落盘：判据是 dirty 而不是 saveTimer。
  // 只看定时器的话，"合批任务已被 saveNow 取消、且那次写失败了"会直接 return true 把变更丢掉。
  function flush() {
    if (saveTimer) { clearTimeout(saveTimer); saveTimer = null; }
    if (!dirty) return lastSave.ok;
    return writeAtomic('flush');
  }
  return {
    configPath, config, loadConfig, saveConfig, saveNow, flushIfDue, writeConfigNow, flush,
    lastSave: () => lastSave,
  };
}

module.exports = {
  createConfig, SAVE_DEBOUNCE_MS,
  SETTING_BOOL, SETTING_INT, SETTING_LIST, SETTING_DEFAULTS,
  MAX_PATH_LEN, MAX_NAME_LEN, MAX_PAGES, MAX_PAGE_APPS,
  isStr, clampInt, stripCtrl, validPathList, sanitizePages,
  HOME_LAYOUT_MAX, DEFAULT_HOME_LAYOUT, homeDefaultLayout, sanitizeHomeLayout, normalizeHomeLayout,
  fullscreenOn, currentSettings,
};
