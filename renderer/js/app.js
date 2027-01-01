// UI 组装与交互：首页+拓展页 / 光点指示 / 滑动切页 / Dock与文件夹自定义 / 使用历史
import { startClock, fetchWeather, loadApps, launch, loadWallpaper, getWallpaperCache, refreshWallTone } from './data.js';
import { HMOS_ICONS } from './hmos-icons.js';
import { moveFocus, markOpener, openPanelFocus, closePanelFocus, anyPanelOpen, savePageFocus, restorePageFocus, focusElement } from './focus.js';
import { createToast } from './toast.js';
import { createDrawer } from './drawer.js';
import { createCursorGlow } from './cursor-glow.js';
import { createCardLight } from './card-light.js';
import { createMusic } from './music.js';
import { createSettings } from './settings.js';
import { createControlCenter } from './control-center.js';
import { createSearch } from './search.js';
import { createMenu } from './menu.js';

const $ = (s) => document.querySelector(s);
const $$ = (s) => [...document.querySelectorAll(s)];
const icon = (n) => HMOS_ICONS[n] || '';
const toast = createToast(() => $('#toast'));
// 音乐卡 + 歌词模块（./music.js）：单例在此创建，先于任何回调执行；icons 以 getter 注入
const musicMod = createMusic({ $, icon, icons: () => icons, currentMusicApp, launchApp });
// TV 菜单子系统（./menu.js）：不注册监听、只提供机制；controlCenter/searchMod 是后段 const，经 getter 惰性注入
const menuMod = createMenu({ $, icon, stageScale, closeDrawer, showBlankMenu,
  panels: { get controlCenter() { return controlCenter; }, get searchMod() { return searchMod; } } });
// 官方图标注入（HarmonyOSIcons.sketch 提取）
function applyIcons() {
  const set = (sel, n) => { const el = $(sel); if (el) el.innerHTML = icon(n); };
  set('#btn-search', 'search');
  // WLAN 保留 HTML 里的线性图标，避免替换成实心图标后与其它状态图标不一致
  const ctl = $('#btn-control');
  if (ctl) ctl.innerHTML = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><path d="M4 8h10M18 8h2M4 16h2M10 16h10"/><circle cx="16" cy="8" r="2.2"/><circle cx="8" cy="16" r="2.2"/></svg>';
  // 个人中心（Windows 账户）按钮：官方 ic_public_contacts 人形
  set('#avatar', 'contacts');
  set('#drawer-close', 'close');
  set('#settings-close', 'close');
  set('#control-close', 'close');
  $$('[data-ico]').forEach(el => { el.innerHTML = icon(el.dataset.ico); });
  const search = $('#drawer-search');
  if (search) {
    // 搜索图标跟弹层文字走：默认白（暗壁纸深色玻璃），body.wall-light 换墨色
    const uri = (color) => `url("data:image/svg+xml,${encodeURIComponent(icon('search').replace(/currentColor/g, color))}")`;
    document.documentElement.style.setProperty('--drawer-search-ico-light', uri('#ffffff'));
    document.documentElement.style.setProperty('--drawer-search-ico-dark', uri('#1c1d24'));
  }
}
applyIcons();

// ---------- 全局 TV 交互内核 · 黏合层 ----------
// 官方依据（华为消费者业务支持文档）：
//  · zh-cn16064481 桌面介绍：在应用图标长按遥控器确认键后拖动到任意位置松开 = 整理桌面；
//    桌面空白处长按确认键 = 进入编辑页面（卡片 / 壁纸入口）
//  · zh-cn16068012：MateTV 系列需长按 OK 键「超过 800ms」才触发拖拽
//  · zh-cn16068011：长按出现选择菜单后须松开 OK 键；按住不放直接移动会触发拖拽使菜单消失
//  · zh-cn16064473：确认键短按=选择，长按=编辑菜单，菜单键长按=控制中心
// 桌面等价映射：指针按住 800ms = OK 键长按；右键 = 菜单键；Enter/Space 长按 = 确认键长按
// 菜单/子菜单/键盘导航/编辑菜单/重命名面板机制已拆到 ./menu.js（menuMod），此处只留
// 指针按压/拖拽/整理状态与事件委托——监听注册顺序与拆分前一致。
const LONG_MS = 800;      // 官方拖拽阈值
const PRESS_TOL = 10;     // 长按判定前允许的抖动
const DRAG_TOL = 8;       // 整理态下进入拖拽的位移

let organizing = false;   // 整理模式（TV 编辑页面）
let press = null;         // 当前按压会话（指针 OK 键）
let dragSess = null;      // 拖拽会话
let keyHold = null;       // 键盘确认键长按
let lastDragTs = 0;       // 拖拽结束后短暂屏蔽切页手势
// ---------- 整理模式（TV 编辑页面） ----------
function enterOrganize(quiet = false) {
  if (organizing) return;
  // 进入整理态时丢弃进行中的切页手势：否则松手后还会翻页，场景也可能停在半路
  if (drag) {
    const s = drag.scene; drag = null;
    if (s) { s.classList.add('swipe-settle'); s.style.transform = ''; setTimeout(() => s.classList.remove('swipe-settle'), 460); }
  }
  organizing = true;
  document.body.classList.add('organizing');
  $('#organize-bar').hidden = false;
  if (!quiet) toast('整理桌面 · 拖动图标调整位置，松开自动保存');
}
function exitOrganize(quiet = false) {
  if (!organizing) return;
  organizing = false;
  document.body.classList.remove('organizing');
  $('#organize-bar').hidden = true;
  menuMod.closeMenu();
  if (!quiet) toast('桌面布局已保存');
}
async function restoreAllCards() {
  homeLayout = cloneDefaultLayout();
  applyTimeWeather(true);
  buildHome();
  let results;
  try {
    results = await Promise.all([
      window.desktop.setSetting('homeLayout', homeLayout),
      window.desktop.setSetting('removedCards', []),
      window.desktop.setSetting('showTimeWeather', true),
    ]);
  } catch (e) {
    console.error('[settings] restore layout invoke failed: ' + (e && e.message));
    toast('首页布局未保存，请重试');
    return;
  }
  // 三个键里只有 showTimeWeather 是关键项（同步落盘并返回 saved:false）；homeLayout/removedCards 走合批保存
  const weatherRes = results[2];
  if (weatherRes && weatherRes.saved === false) {
    console.error('[settings] restore layout save failed: ' + (weatherRes.saveError || ''));
    toast('首页布局未保存，请重试');
    return;
  }
  toast('已恢复默认首页布局与时间天气');
}
// 壁纸子项：内置 3 张预设 + 选择本地文件；父项点击（鼠标）仍直接打开本地选择
function wallpaperMenuChildren() {
  const pick = { label: '选择本地图片…', ico: 'folder', fn: () => window.desktop.pickWallpaper() };
  if (typeof window.desktop.getWallpaperPresets !== 'function') return [pick];
  return Promise.all([window.desktop.getWallpaperPresets(), window.desktop.getSettings()])
    .then(([presets, s]) => {
      const list = (presets || []).map(p => ({
        label: p.name, ico: 'view_grid',
        svg: s && s.wallpaper === p.path ? icon('allread') : '',
        fn: () => window.desktop.setWallpaperPreset(p.id).then(ok => {
          if (ok) toast(`已切换壁纸：${p.name}`);
        }),
      }));
      return list.length ? [...list, { sep: true }, pick] : [pick];
    })
    .catch(() => [pick]);
}
// 桌面空白菜单：只留四项高频入口；添加卡片 / Dock / 拓展屏分别由整理工具条、设置与页码栏「+」进入
function showBlankMenu(x, y) {
  const items = [
    { label: organizing ? '完成整理' : '整理桌面', ico: organizing ? 'allread' : 'more',
      fn: () => organizing ? exitOrganize() : enterOrganize() },
    { label: '更换壁纸…', ico: 'folder', fn: () => window.desktop.pickWallpaper(), children: wallpaperMenuChildren },
    { label: 'MateTV 设置', ico: 'settings', fn: () => settings.open() },
  ];
  if (!homeLayoutIsDefault() || !timeWeatherOn) items.push({ label: '恢复默认布局', ico: 'refresh', fn: restoreAllCards });
  items.push({ sep: true }, { label: '显示原桌面', ico: 'close', fn: () => window.desktop.showOriginalDesktop() });
  menuMod.showMenu(x, y, items);
}

// ---------- 拖拽排序（iOS 式：浮起 ghost + 占位让位 + 跨区移动） ----------
// 各区域只暴露顺序读写，拖拽引擎不关心具体渲染与持久化细节
const SORT_ZONES = {
  dock: { max: 6, label: 'Dock 常用区',
    get() { return dockFreqApps().map(a => a.path); },
    set(a) { dockApps = a; saveDock(); } },
  folder: { max: 9, label: '常用文件夹',
    get() { return folderCurrent().map(a => a.path); },
    set(a) { folderList = a; window.desktop.setSetting('folderApps', a); } },
  video: { max: 9, label: '影视',
    get() { return videoList().map(a => a.path); },
    set(a) { videoOrder = a; window.desktop.setSetting('videoApps', a); } },
  ext: { label: '拓展屏',
    get() { return currentExt() ? currentExt().apps.slice() : null; },
    set(a) { const p = currentExt(); if (p) { p.apps = a; savePages(); } } },
};
function rebuildDesktop() { buildDock(); buildHome(); if (currentExt()) renderExt(); }
function stageScale() {
  return parseFloat(getComputedStyle(document.documentElement).getPropertyValue('--s')) || 1;
}
function startDrag(el, ev) {
  if (!el || !el.dataset.path || dragSess) return;
  const r = el.getBoundingClientRect();
  const s = stageScale();
  // 必须在把 ghost 挪到 body 之前取：挪走后 el 已不在 [data-sort-zone] 里，closest() 只会得到 null
  const srcZone = el.closest('[data-sort-zone]')?.dataset.sortZone || null;
  const prevStyle = el.getAttribute('style'); // 无图标的 Dock 项靠内联 background 兜底，不能直接清空
  const ph = document.createElement('div');
  ph.className = 'sort-placeholder';
  ph.style.width = (r.width / s) + 'px';   // 舞台内 CSS px 需反缩放
  ph.style.height = (r.height / s) + 'px';
  el.parentNode.insertBefore(ph, el);
  // ghost 提到 body（不受舞台 zoom 影响），并固化内部图标尺寸
  // 记录 .tile 原来的内联尺寸；离开 zoom 舞台期间会把像素尺寸写进 style，
  // 拖拽结束必须还原，否则回到缩放舞台后每次 ×--s 累积放大（图标越拖越大）
  const tileStyles = [...el.querySelectorAll('.tile')].map(t => {
    const tr = t.getBoundingClientRect();
    return { t, w: tr.width, h: tr.height, prevW: t.style.width, prevH: t.style.height };
  });
  document.body.appendChild(el);
  for (const x of tileStyles) { x.t.style.width = x.w + 'px'; x.t.style.height = x.h + 'px'; }
  el.classList.add('sort-dragging');
  Object.assign(el.style, {
    position: 'fixed', left: r.left + 'px', top: r.top + 'px',
    width: r.width + 'px', height: r.height + 'px', zIndex: '60', margin: '0',
  });
  dragSess = {
    el, ph, path: el.dataset.path,
    srcZone, prevStyle,
    ox: ev.clientX - r.left, oy: ev.clientY - r.top, hit: null, overPath: null, tileStyles,
  };
  document.body.classList.add('sorting');
  menuMod.guardClick(el);
  moveDrag(ev);
}
function placePlaceholder(zone, x, y) {
  const d = dragSess; if (!d) return;
  const items = [...zone.children].filter(c => c.dataset.path && c !== d.el && c !== d.ph);
  if (!items.length) { d.overPath = null; if (d.ph.parentNode !== zone || d.ph !== zone.firstChild) zone.insertBefore(d.ph, zone.firstChild); return; }
  let best = null, bestDist = Infinity;
  for (const it of items) {
    const r = it.getBoundingClientRect();
    const dist = Math.hypot(x - (r.left + r.width / 2), y - (r.top + r.height / 2));
    if (dist < bestDist) { bestDist = dist; best = it; }
  }
  const r = best.getBoundingClientRect();
  const cx = r.left + r.width / 2, cy = r.top + r.height / 2;
  d.overPath = best.dataset.path || null; // 目标已满时用于“换位”：与落点处这一项交换
  const after = Math.abs(y - cy) / Math.max(r.height, 1) > Math.abs(x - cx) / Math.max(r.width, 1) ? y > cy : x > cx;
  let ref = after ? best.nextSibling : best;
  if (ref === null) ref = [...zone.children].find(c => !c.dataset.path) || null; // 「添加」键恒在末尾
  if (ref === d.ph) return;
  if (d.ph.parentNode !== zone || d.ph.nextSibling !== ref) zone.insertBefore(d.ph, ref);
}
function moveDrag(ev) {
  const d = dragSess; if (!d) return;
  d.el.style.left = (ev.clientX - d.ox) + 'px';
  d.el.style.top = (ev.clientY - d.oy) + 'px';
  let hit = null;
  for (const z of document.querySelectorAll('[data-sort-zone]')) {
    if (!z.getClientRects().length) continue;
    const r = z.getBoundingClientRect();
    if (ev.clientX >= r.left - 22 && ev.clientX <= r.right + 22 && ev.clientY >= r.top - 22 && ev.clientY <= r.bottom + 22) { hit = z; break; }
  }
  if (!hit) return;
  if (d.hit && d.hit !== hit) d.hit.classList.remove('sort-target');
  d.hit = hit; hit.classList.add('sort-target');
  placePlaceholder(hit, ev.clientX, ev.clientY);
}
function finishDrag() {
  const d = dragSess; if (!d) return;
  dragSess = null;
  lastDragTs = performance.now();
  d.hit?.classList.remove('sort-target');
  document.body.classList.remove('sorting');
  const zoneEl = d.ph.parentElement;
  const zoneId = zoneEl?.closest('[data-sort-zone]')?.dataset.sortZone || d.srcZone;
  d.ph.replaceWith(d.el);
  d.el.classList.remove('sort-dragging', 'tv-pressing');
  if (d.prevStyle) d.el.setAttribute('style', d.prevStyle); else d.el.removeAttribute('style');
  for (const x of d.tileStyles || []) { x.t.style.width = x.prevW; x.t.style.height = x.prevH; }
  const def = SORT_ZONES[zoneId];
  if (!def || def.readonly) {
    
    rebuildDesktop(); return;
  }
  const order = [...(zoneEl?.querySelectorAll(':scope > [data-path]') || [])].map(x => x.dataset.path);
  const desired = [...new Set(order)];
  const src = d.srcZone && d.srcZone !== zoneId ? SORT_ZONES[d.srcZone] : null;
  const srcList = src && !src.readonly ? src.get() : null;
  let displaced = null;
  if (def.max && desired.length > def.max) {
    // 跨区拖入已满的区域：不做生硬拒绝，改为与落点处那一项换位（两区数量不变）
    if (srcList && desired.length === def.max + 1) {
      const hover = d.overPath && d.overPath !== d.path && desired.includes(d.overPath) ? d.overPath : null;
      displaced = hover || [...desired].reverse().find(p => p !== d.path) || null;
    }
    if (displaced) desired.splice(desired.indexOf(displaced), 1);
    else { const zoneName = (zoneId === 'folder' || zoneId === 'video') ? zoneTitle(zoneId) : def.label; toast(`「${zoneName}」最多 ${def.max} 个`); rebuildDesktop(); return; }
  }
  if (srcList) {
    const next = srcList.filter(p => p !== d.path);
    if (displaced) {
      const at = srcList.indexOf(d.path);
      next.splice(at < 0 ? next.length : Math.min(at, next.length), 0, displaced);
    }
    src.set(next);
  }
  def.set(desired);
  rebuildDesktop();
  toast('桌面布局已保存');
}
function cancelPress() {
  if (!press) return;
  clearTimeout(press.t);
  press.el?.classList.remove('tv-pressing');
  press = null;
}

// 右键 = 菜单键：图标出自身菜单，空白出桌面菜单，输入框出编辑菜单；全局屏蔽 Chromium 原生菜单
document.addEventListener('contextmenu', (e) => {
  e.preventDefault();
  const field = e.target.closest?.('input, textarea, [contenteditable]');
  if (field && menuMod.isTextEditable(field)) {
    e.stopPropagation();
    menuMod.showEditMenu(e.clientX, e.clientY, field);
    return;
  }
  const el = e.target.closest?.('[data-tv-menu]');
  // 右键目标就是本次菜单的焦点归还对象；空白右键不继承旧焦点，避免关闭后焦点乱跳
  menuMod.setMenuOpenerHint(el || null);
  try {
    if (el && el.__tvMenu) { e.stopPropagation(); el.__tvMenu(e); return; } // 右键不产生 click，无需抑制
    if (menuMod.isBlankTarget(e.target)) showBlankMenu(e.clientX, e.clientY);
  } finally {
    menuMod.setMenuOpenerHint(undefined);
  }
});
// 舞台缩放/窗口尺寸变化后菜单定位会失效：直接收起，避免悬空在旧像素位置
addEventListener('resize', () => menuMod.closeMenu(false));
// 指针按压 = OK 键按住：800ms 触发；松开保留菜单，按住移动则菜单消失进入拖拽
document.addEventListener('pointerdown', (e) => {
  if (e.button !== 0) return;
  const el = e.target.closest?.('[data-tv-menu]');
  const blank = !el && menuMod.isBlankTarget(e.target);
  if (!el && !blank) return;
  cancelPress();
  press = { el, blank, x: e.clientX, y: e.clientY, fired: false, instant: !!(organizing && el), t: 0, src: e.target };
  if (press.instant) return; // 整理态：按下即可拖，无需再等 800ms
  if (el) el.classList.add('tv-pressing');
  press.t = setTimeout(() => {
    if (!press || press.fired) return;
    press.fired = true;
    press.el?.classList.remove('tv-pressing');
    if (press.blank) { enterOrganize(true); return; } // 空白处 → 编辑页面工具条
    enterOrganize(true);
    menuMod.fireMenu(press.el, {
      clientX: press.x, clientY: press.y, target: press.src,
      preventDefault() {}, stopPropagation() {}, synthetic: true,
    });
  }, LONG_MS);
}, true);
document.addEventListener('pointermove', (e) => {
  if (dragSess) { moveDrag(e); return; }
  if (!press) return;
  const dist = Math.hypot(e.clientX - press.x, e.clientY - press.y);
  if (!press.fired && !press.instant) { if (dist > PRESS_TOL) cancelPress(); return; }
  if (press.blank) return;
  if (dist > (press.instant ? DRAG_TOL : 12) && !dragSess) {
    menuMod.closeMenu();               // 官方：不松开就移动 → 选择菜单消失，开始拖拽
    startDrag(press.el, e);
  }
});
for (const type of ['pointerup', 'pointercancel']) {
  document.addEventListener(type, () => {
    const p = press;
    if (dragSess) finishDrag();
    cancelPress();
    if (p && p.fired && p.el) menuMod.guardClick(p.el); // 长按松手后的 click 不应启动应用（按住多久都不会提前过期）
  });
}
addEventListener('blur', () => { if (dragSess) finishDrag(); cancelPress(); }); // 指针移出窗口兜底
// 整理态下短按图标 = 选中（弹菜单，不启动应用）；点空白 = 完成整理
document.addEventListener('click', (e) => {
  if (menuMod.blockedByClickGuard(e)) { e.preventDefault(); e.stopPropagation(); return; }
  if (!organizing) return;
  if (e.target.closest?.(menuMod.PANEL_SEL)) return;
  const el = e.target.closest?.('[data-tv-menu]');
  if (el && el.__tvMenu) { e.preventDefault(); e.stopPropagation(); menuMod.fireMenu(el, menuMod.menuEvent(el)); return; }
  if (menuMod.isBlankTarget(e.target)) exitOrganize();
}, true);
document.addEventListener('dragstart', (e) => { if (organizing || dragSess) e.preventDefault(); }); // 禁用原生 HTML5 拖放

document.addEventListener('pointerdown', (e) => {
  menuMod.setLastPointerType(e.pointerType || 'mouse');
  if (!e.target.closest('#ctx-menu, #ctx-submenu')) menuMod.closeMenu(false); // 点别处收起：不把焦点抢回旧菜单打开者
  if (!e.target.closest('#mini-prompt')) $('#mini-prompt').hidden = true;
}, true);
// 编辑页面工具条：卡片 / 常驻 Dock / 壁纸 / 完成
$('#ob-cards').addEventListener('click', () => openDrawer(currentExt() ? 'page' : 'folder'));
$('#ob-dock').addEventListener('click', () => openDrawer('dock'));
$('#ob-wall').addEventListener('click', () => window.desktop.pickWallpaper());
$('#ob-done').addEventListener('click', () => exitOrganize());

// ---------- 壁纸与时钟 ----------
loadWallpaper($('#wallpaper'));
// 时钟每秒 tick，但只有分钟/日期真的变了才写 DOM（否则每秒 4 次同值写入 = 无谓重绘）
const clockText = {};
const setClockText = (sel, text) => {
  if (clockText[sel] === text) return;
  clockText[sel] = text;
  const el = $(sel);
  if (el) el.textContent = text;
};
startClock(({ hh, mm, date, week, lunar }) => {
  setClockText('#clock', `${hh}:${mm}`);
  setClockText('#ext-clock', `${hh}:${mm}`); // 拓展页右上角小玻璃时钟
  setClockText('#dl-date', `${date}${week}`);
  setClockText('#dl-lunar', lunar);
});

// ---------- 天气（日期线内） ----------
// 单色线性图标：emoji 在亮壁纸上色彩杂、破坏统一感
const WICON = {
  sun: '<circle cx="12" cy="12" r="3.6"/><path d="M12 2.6v2.2M12 19.2v2.2M2.6 12h2.2M19.2 12h2.2M5.2 5.2l1.6 1.6M17.2 17.2l1.6 1.6M18.8 5.2l-1.6 1.6M6.8 17.2l-1.6 1.6"/>',
  cloud: '<path d="M7 16.5h9.2a3.3 3.3 0 0 0 .3-6.6A5.4 5.4 0 0 0 6.3 8.9 3.6 3.6 0 0 0 7 16.5z"/>',
  rain: '<path d="M7 14h9.2a3.3 3.3 0 0 0 .3-6.6A5.4 5.4 0 0 0 6.3 6.4 3.6 3.6 0 0 0 7 14z"/><path d="M8.4 16.6l-.9 2.4M12 16.6l-.9 2.4M15.6 16.6l-.9 2.4"/>',
  snow: '<path d="M7 14h9.2a3.3 3.3 0 0 0 .3-6.6A5.4 5.4 0 0 0 6.3 6.4 3.6 3.6 0 0 0 7 14z"/><path d="M8.4 16.6v2.6M7.4 17.2l2 1.4M9.4 17.2l-2 1.4M14.6 16.6v2.6M13.6 17.2l2 1.4M15.6 17.2l-2 1.4"/>',
  storm: '<path d="M7 14h9.2a3.3 3.3 0 0 0 .3-6.6A5.4 5.4 0 0 0 6.3 6.4 3.6 3.6 0 0 0 7 14z"/><path d="M11.6 15.6L9.9 18.6h2.5l-1.1 2.5"/>',
  fog: '<path d="M7 12.5h9.2a3.3 3.3 0 0 0 .3-6.6A5.4 5.4 0 0 0 6.3 4.9 3.6 3.6 0 0 0 7 12.5z"/><path d="M5.5 15.5h13M7.5 18.8h9"/>',
};
function weatherIcon(code) {
  let k = 'cloud';
  if (code === 0 || code === 1) k = 'sun';
  else if (code === 45 || code === 48) k = 'fog';
  else if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) k = 'rain';
  else if ((code >= 71 && code <= 77) || code === 85 || code === 86) k = 'snow';
  else if (code >= 95) k = 'storm';
  return `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">${WICON[k]}</svg>`;
}

let weatherTimer = 0;
let timeWeatherOn = true; // 卡片可见性（applyTimeWeather 维护）：删除卡片后不再联网

// 天气自动刷新循环：卡片被删除（showTimeWeather=false）时卡片隐藏，IP 定位与天气请求
// 回来的数据无处展示，属于纯外网噪音——此时完全停手：不请求、不排下一轮。
function stopWeatherCycle() {
  if (weatherTimer) { clearTimeout(weatherTimer); weatherTimer = 0; }
}
function startWeatherCycle() {
  stopWeatherCycle();
  if (!timeWeatherOn) return; // 卡片已删除：不发起任何请求
  refreshWeather();
}
async function refreshWeather() {
  if (!timeWeatherOn) { stopWeatherCycle(); return; } // 卡片已删除：不发起任何请求
  let ok = false;
  try {
    const w = await fetchWeather();
    const wi = $('#dl-wicon'), wt = $('#dl-wtemp'), wd = $('#dl-wdesc');
    if (wi) wi.innerHTML = weatherIcon(w.code);
    if (wt) wt.textContent = `${w.temp}°`;
    if (wd) wd.textContent = [w.desc, w.city].filter(Boolean).join(' · ');
    ok = true;
  } catch (e) {
    console.warn('weather failed:', e);
  }
  stopWeatherCycle();
  if (!timeWeatherOn) return; // 期间被删除：不再排下一轮
  // 成功每 30 分钟刷新；三路定位/天气失败后 60 秒重试，不让一次断网锁死到下一轮
  weatherTimer = setTimeout(refreshWeather, ok ? 30 * 60 * 1000 : 60 * 1000);
}

// 时间天气胶囊：长按 / 右键可删除（持久化到 showTimeWeather；恢复全部找回）
function applyTimeWeather(on) {
  const next = on !== false;
  const changed = next !== timeWeatherOn;
  timeWeatherOn = next;
  const el = $('#hero');
  if (el) el.hidden = !timeWeatherOn;
  const mini = $('#ext-clock');
  if (mini) mini.hidden = !timeWeatherOn; // 小时间也跟随「删除时间天气」开关
  // 只有可见性翻转才动刷新循环，避免每次设置广播都重拉一次天气
  if (changed) { if (timeWeatherOn) startWeatherCycle(); else stopWeatherCycle(); }
}
function setTimeWeatherEnabled(on) {
  applyTimeWeather(on);
  window.desktop.setSetting('showTimeWeather', timeWeatherOn);
  toast(timeWeatherOn ? '已显示时间天气' : '已隐藏时间天气，可在设置「天气与位置」或「恢复首页布局」找回');
}
menuMod.bindLongPress($('#hero'), (e) => menuMod.showMenu(e.clientX, e.clientY, [
  { label: '刷新天气', ico: 'refresh', fn: refreshWeather },
  { sep: true },
  { label: '删除时间天气', ico: 'delete', danger: true, fn: () => setTimeWeatherEnabled(false) },
]));

// ---------- 应用图标 ----------
let icons = {};
window.desktop.onIconsReady((map) => {
  icons = map;
  if (!$('#drawer').hidden) buildDrawer();
  // 图标只影响图标本体：就地回填 <img>，不再整块重建 Dock 与首页
  // （整块重建会让几十个 <img> 全部重新发起请求，且丢失现有焦点节点）
  syncZoneIcons();
  musicMod.render(); // 音乐卡封面 / 已绑定应用图标来自 icons
});
function hueOf(name) {
  let h = 0;
  for (const c of name) h = (h * 31 + c.codePointAt(0)) % 360;
  return h;
}
function fillIcon(el, app) {
  const src = icons[app.path];
  if (src) {
    el.classList.add('has-ico');
    el.textContent = '';
    const img = document.createElement('img');
    img.src = src; img.alt = '';
    el.appendChild(img);
  } else {
    const h = hueOf(app.name);
    el.style.background = `linear-gradient(140deg, hsl(${h} 62% 52%), hsl(${(h + 40) % 360} 58% 38%))`;
    el.textContent = (app.name.trim()[0] || '?').toUpperCase();
  }
}
function makeTile(app) {
  const t = document.createElement('div');
  t.className = 'tile';
  fillIcon(t, app);
  return t;
}
// 图标就绪后把已有节点里的图标就地换成 <img>：不重建按钮、不重挂监听、保留焦点
function syncZoneIcons() {
  const byPath = new Map(allApps().map(a => [a.path, a]));
  const roots = ['#dock-freq', '#dock-recent', '#ext-grid'].map(sel => $(sel)).concat([...document.querySelectorAll('#home-row .hf-grid')]);
  for (const root of roots) {
    if (!root) continue;
    for (const el of root.querySelectorAll('[data-path]')) {
      const app = byPath.get(el.dataset.path);
      const src = app && icons[app.path];
      if (!src) continue;
      const holder = el.querySelector('.tile') || el; // Dock 项直接填在按钮上，卡片/文件夹项填在 .tile 上
      const img = holder.querySelector('img');
      if (img) { if (img.getAttribute('src') !== src) img.src = src; }
      else fillIcon(holder, app);
    }
  }
}

// ---------- 数据 ----------
let appsData = { dock: [], rest: [] };
let usageList = [];          // 曾经用过的应用（持久历史，按最近排序）
let dockApps = null;         // null = 自动优先列表
const HOME_DEFAULT_LAYOUT = [
  { id: 'music', type: 'music', span: 2 },
  { id: 'video', type: 'folder', span: 1, title: '影视', zone: 'video', cols: 3 },
  { id: 'folder', type: 'folder', span: 1, title: '常用', zone: 'folder', cols: 3 },
];
let homeLayout = null;       // 首页 bento 布局（主进程校验后下发）：[{id,type,span,...}]
const cloneDefaultLayout = () => HOME_DEFAULT_LAYOUT.map(c => ({ ...c }));
const currentHomeLayout = () => (Array.isArray(homeLayout) && homeLayout.length ? homeLayout : HOME_DEFAULT_LAYOUT);
let folderList = null;       // null = 自动（历史+Dock+全部）
let videoOrder = null;       // null = 自动匹配影视应用；数组 = 整理模式保存的顺序
let musicApps = null;        // null = 自动匹配音乐应用；数组 = 用户指定（取第一个仍已安装的）
function materializeVideoOrder() {
  if (!videoOrder) videoOrder = folderApps('video').map(a => a.path);
}
const allApps = () => [...appsData.dock, ...appsData.rest];
const knownPaths = () => new Set(allApps().map(a => a.path)); // 已安装应用集合，用于过滤卸载残留
const appByPath = (p) => allApps().find(a => a.path === p) || { name: p.split('\\').pop().replace(/\.lnk$/i, ''), path: p };
const pathsOf = (apps) => apps.map(a => a.path);
// 固定区域去重：Dock 常驻 > 影视卡 > 常用文件夹 > 最近使用；历史 Dock 按时间独立展示
function uniqueApps(paths, used = new Set(), max = Infinity) {
  const known = knownPaths(), out = [];
  for (const p of paths) {
    if (out.length >= max) break;
    if (!p || used.has(p) || !known.has(p)) continue;
    used.add(p); out.push(appByPath(p));
  }
  return out;
}
// 音乐卡唯一数据源：用户指定（musicApps）优先，失效或未指定时回退到自动匹配
function currentMusicApp() {
  for (const p of musicApps || []) {
    if (p && knownPaths().has(p)) return appByPath(p);
  }
  return folderApps('music')[0] || null;
}
function setMusicApp(app) {
  // 已显式指定同一应用：视为无变化，不重复写配置也不弹提示
  if (musicApps && musicApps.length === 1 && musicApps[0] === app.path) return false;
  musicApps = [app.path];
  window.desktop.setSetting('musicApps', musicApps);
  rebuildDesktop();
  toast(`音乐卡已切换为「${app.name}」`);
  return true;
}
function clearMusicApp() {
  if (!musicApps) return false;
  musicApps = null;
  window.desktop.setSetting('musicApps', null);
  rebuildDesktop();
  toast('音乐卡已恢复自动匹配');
  return true;
}
// 影视卡唯一数据源：自定义顺序优先，并排除已在 Dock 常驻区显示的应用
function videoList() {
  const used = new Set(pathsOf(dockFreqApps()));
  return uniqueApps(videoOrder || pathsOf(folderApps('video')), used, FOLDERS.video.max);
}
function addVideoApp(app) {
  materializeVideoOrder();
  if (videoList().some(a => a.path === app.path)) return toast(`已在「${zoneTitle('video')}」中`);
  const current = videoList();
  // 已满时列出当前视频应用，选一个替换；取消时不做任何改动
  if (current.length >= FOLDERS.video.max) {
    menuMod.showMenu(innerWidth / 2, innerHeight / 2, [
      ...current.map((old) => ({
        label: `替换「${old.name}」`, ico: 'add', fn: () => {
          detachFromOtherHome(app, 'video');
          materializeVideoOrder();
          videoOrder = pathsOf(videoList()).map((p) => p === old.path ? app.path : p);
          window.desktop.setSetting('videoApps', videoOrder);
          rebuildDesktop();
          toast(`已用「${app.name}」替换「${old.name}」`);
        },
      })),
      { label: '取消', ico: 'close', fn: () => {} },
    ], { title: `${zoneTitle('video')}已满（${FOLDERS.video.max} 格）`, desc: `选择要替换为「${app.name}」的应用` });
    return;
  }
  detachFromOtherHome(app, 'video');
  materializeVideoOrder();
  videoOrder = pathsOf(videoList());
  videoOrder.push(app.path);
  window.desktop.setSetting('videoApps', videoOrder);
  rebuildDesktop();
  toast(`已添加「${app.name}」到${zoneTitle('video')}`);
}
function removeVideoApp(app) {
  materializeVideoOrder();
  videoOrder = pathsOf(videoList()).filter(p => p !== app.path);
  window.desktop.setSetting('videoApps', videoOrder);
  rebuildDesktop();
  toast(`已从「${zoneTitle('video')}」移除「${app.name}」`);
}
function findApp(names) {
  for (const n of names) {
    const hits = allApps()
      .filter(a => a.name.toLowerCase().includes(n.toLowerCase()))
      .sort((a, b) => a.name.length - b.name.length);
    if (hits[0]) return hits[0];
  }
  return null;
}
async function launchApp(app) {
  if (!app) return openDrawer(false);
  // 宿主 launch-app 约定：true/''=已启动或已激活；false=参数或白名单拦截；非空字符串=失败原因
  let result;
  try {
    result = await launch(app.path, app.name);
  } catch (e) {
    result = 'invoke failed';
  }
  if (result !== true && result !== '') {
    toast(`「${app.name || '应用'}」无法打开，可能已移动或卸载`);
    return; // 启动失败不写使用记录，避免失效路径污染常用排序
  }
  window.desktop.recordUsage({ path: app.path, name: app.name });
}
// 使用记录只影响历史 Dock 与自动模式下的首页文件夹
window.desktop.onUsageChanged(async () => {
  usageList = await window.desktop.getUsage();
  buildDockRecent();
  buildHome();
});

// ---------- 实机首页卡片 ----------
function folderCurrent() {
  const used = new Set(pathsOf([...dockFreqApps(), ...videoList()]));
  const paths = folderList || [...pathsOf(usageList), ...pathsOf(appsData.dock), ...pathsOf(allApps())];
  return uniqueApps(paths, used, 9);
}
function materializeFolder() {
  if (!folderList) folderList = folderCurrent().map(a => a.path);
}
// 添加即移动：从其他首页固定区域（Dock / 影视 / 常用文件夹）移出，保持不重复入口
function detachFromOtherHome(app, keep) {
  if (keep !== 'dock' && dockFreqApps().some(a => a.path === app.path)) {
    materializeDock();
    dockApps = pathsOf(dockFreqApps()).filter(p => p !== app.path);
    saveDock();
  }
  if (keep !== 'video' && videoList().some(a => a.path === app.path)) {
    materializeVideoOrder();
    videoOrder = pathsOf(videoList()).filter(p => p !== app.path);
    window.desktop.setSetting('videoApps', videoOrder);
  }
  if (keep !== 'folder' && folderCurrent().some(a => a.path === app.path)) {
    materializeFolder();
    folderList = folderList.filter(p => p !== app.path);
    window.desktop.setSetting('folderApps', folderList);
  }
}
function miniIconButton(app, label, onMenu) {
  const b = document.createElement('button');
  b.className = 'mini-btn';
  b.dataset.path = app.path;
  b.title = (label || app.name) + '（长按 / 右键打开菜单）';
  b.setAttribute('aria-label', b.title);
  b.appendChild(makeTile(app));
  b.addEventListener('click', (e) => { e.stopPropagation(); launchApp(app); });
  b.addEventListener('keydown', (e) => { if (e.key === 'Enter') { e.stopPropagation(); b.click(); } });
  const menu = onMenu || ((e) => menuMod.showMenu(e.clientX, e.clientY, [
    { label: '打开', ico: 'play', fn: () => launchApp(app) },
    { label: `添加到${zoneTitle('folder')}`, ico: 'add', fn: () => addFolderApp(app) },
  ]));
  menuMod.bindLongPress(b, (e) => { e.stopPropagation(); menu(e); });
  return b;
}
// ---------- 首页布局（区域级增量渲染 / 文件夹卡 / buildHome）；音乐卡 + 歌词已拆到 ./music.js（musicMod）----------

// 区域级增量渲染：已有 [data-path] 节点按路径复用，只创建新增项、移除消失项、调整顺序。
// Dock 与首页在每次打开应用（使用记录变化）、图标就绪时都会刷新，整块 innerHTML='' 重建
// 会把几十个按钮与 <img> 全部丢弃重造；这里保持节点身份不变，只改真正变化的部分。
function syncZone(zone, items, create, update) {
  if (!zone) return;
  const stale = new Map();
  for (const el of zone.children) if (el.dataset.path) stale.set(el.dataset.path, el);
  let prev = null;
  for (const item of items) {
    let el = stale.get(item.path);
    if (el) stale.delete(item.path);
    else el = create(item);
    if (update) update(el, item);
    const ref = prev ? prev.nextSibling : zone.firstChild;
    if (el !== ref) zone.insertBefore(el, ref);
    prev = el;
  }
  for (const el of stale.values()) el.remove();
}
// 文件夹卡通用构建：影视（zone=video）与常用（zone=folder）统一 3×3 图标网格
function folderCardTitle(el) {
  const desc = currentHomeLayout().find(c => c.id === el.dataset.cardId);
  if (desc && desc.title) return desc.title;
  return (desc ? desc.zone : el.dataset.zone) === 'video' ? '影视' : '常用';
}
// zone 维度标题：菜单 / toast / 抽屉标题统一走这里，重命名后不再冒出旧名称
function zoneTitle(zone) {
  const desc = currentHomeLayout().find(c => c.type === 'folder' && c.zone === zone);
  return (desc && desc.title) || (zone === 'video' ? '影视' : '常用');
}
function buildFolderCard(el) {
  const desc = currentHomeLayout().find(c => c.id === el.dataset.cardId) || {
    id: el.dataset.cardId, zone: el.dataset.zone, cols: Number(el.dataset.cols) || 3,
  };
  const zone = desc.zone === 'video' ? 'video' : 'folder';
  const cols = 3;
  const max = 9;
  const title = desc.title || (zone === 'video' ? '影视' : '常用');
  const list = zone === 'video' ? videoList() : folderCurrent();
  const grid = el.querySelector('.hf-grid');
  if (!grid) return;
  // 模板不能再写死 folder：影视卡的拖拽区域必须报自己的 zone，跨卡移动才写对配置
  grid.dataset.sortZone = zone;
  el.dataset.cols = String(cols);
  el.setAttribute('aria-label', title);
  el.title = `${title}（长按 / 右键打开菜单）`;
  syncZone(grid, list, (app) => {
    const b = document.createElement('button');
    b.className = 'mini-btn';
    b.dataset.path = app.path;
    b.title = app.name + '（长按 / 右键打开菜单）';
    b.setAttribute('aria-label', app.name);
    b.appendChild(makeTile(app));
    b.addEventListener('click', (e) => { e.stopPropagation(); launchApp(app); });
    menuMod.bindLongPress(b, (e) => {
      e.stopPropagation();
      if (zone === 'video') {
        menuMod.showMenu(e.clientX, e.clientY, [
          { label: '打开', ico: 'play', fn: () => launchApp(app) },
          { label: `从「${title}」移除`, ico: 'delete', danger: true, fn: () => removeVideoApp(app) },
        ]);
        return;
      }
      menuMod.showMenu(e.clientX, e.clientY, [
        { label: '打开', ico: 'play', fn: () => launchApp(app) },
        { label: `添加应用到「${title}」`, ico: 'add', fn: () => openDrawer('folder') },
        { label: `从「${title}」移除`, ico: 'delete', danger: true, fn: () => {
          materializeFolder();
          folderList = folderList.filter(p => p !== app.path);
          window.desktop.setSetting('folderApps', folderList);
          rebuildDesktop();
          toast(`已从「${title}」移除「${app.name}」`);
        } },
      ]);
    });
    return b;
  });
  // 空态 / 未满时的添加入口
  const empty = grid.querySelector('.wide-empty');
  const add = grid.querySelector('.folder-add');
  if (!list.length) {
    if (add) add.remove();
    if (!empty) {
      const box = document.createElement('div');
      box.className = 'wide-empty';
      const a = document.createElement('button');
      a.className = 'wide-empty-ico mini-btn';
      a.title = `添加应用到「${title}」`;
      a.setAttribute('aria-label', a.title);
      a.innerHTML = icon('add');
      a.addEventListener('click', (e) => { e.stopPropagation(); openDrawer(zone); });
      box.appendChild(a);
      const t = document.createElement('span');
      t.textContent = '添加应用';
      box.appendChild(t);
      grid.appendChild(box);
    }
    return;
  }
  if (empty) empty.remove();
  if (list.length < max) {
    if (!add) {
      const a = document.createElement('button');
      a.className = 'mini-btn folder-add';
      a.title = `添加应用到「${title}」`;
      a.innerHTML = icon('add');
      a.addEventListener('click', (e) => { e.stopPropagation(); openDrawer(zone); });
      grid.appendChild(a);
    } else if (grid.lastElementChild !== add) {
      grid.appendChild(add);
    }
  } else if (add) add.remove();
}
// 按 homeLayout 装配首页 DOM 顺序与栅格列数；复用音乐卡常驻节点，文件夹卡按 id 复用
function buildHomeLayoutDom() {
  const row = $('#home-row');
  if (!row) return [];
  const layout = currentHomeLayout();
  const music = musicMod.card(); // 单例节点：即使当前不在 DOM 中也能按布局重新挂回
  const tpl = $('#tpl-card-folder');
  const existing = new Map([...row.querySelectorAll('.home-folder')].map(el => [el.dataset.cardId, el]));
  const keep = new Set();
  const frag = [];
  let spanSum = 0;
  for (const desc of layout) {
    if (!desc || typeof desc !== 'object') continue;
    if (desc.type === 'music') {
      keep.add('music');
      if (music) { music.dataset.cardType = 'music'; bindHomeCardMenu(music); frag.push(music); }
      spanSum += 2;
      continue;
    }
    if (desc.type !== 'folder') continue;
    keep.add(desc.id);
    let el = existing.get(desc.id);
    if (!el && tpl && tpl.content && tpl.content.firstElementChild) {
      el = tpl.content.firstElementChild.cloneNode(true);
      el.dataset.cardId = desc.id;
      el.dataset.cardType = 'folder';
    }
    if (!el) continue;
    el.id = 'home-' + desc.id;
    el.dataset.zone = desc.zone === 'video' ? 'video' : 'folder';
    el.dataset.cardType = 'folder';
    el.dataset.cols = '3';
    el.setAttribute('aria-label', desc.title || '文件夹');
    el.title = (desc.title || '文件夹') + '（长按 / 右键打开菜单）';
    bindHomeCardMenu(el);
    frag.push(el);
    spanSum += 1;
  }
  for (const [id, el] of existing) if (!keep.has(id)) el.remove();
  frag.forEach((el, i) => {
    const cur = row.children[i];
    if (cur !== el) row.insertBefore(el, cur || null);
  });
  while (row.children.length > frag.length) row.lastElementChild.remove();
  row.style.gridTemplateColumns = `repeat(${Math.max(1, spanSum)}, 272px)`;
  return frag;
}
function buildHome() {
  const cards = buildHomeLayoutDom();
  for (const card of cards) if (card.dataset.cardType === 'folder') buildFolderCard(card);
  musicMod.render(); // 音乐卡：launcher / SMTC 播放态由 renderMusicCard 增量渲染
}
// 文件夹卡空白处（含标题栏 / 网格空隙）点击 → 打开该区域的管理抽屉
$('#home-row').addEventListener('click', (e) => {
  if (organizing) return;
  const card = e.target.closest('.home-folder');
  if (!card || e.target.closest('button')) return;
  openDrawer(card.dataset.zone === 'video' ? 'video' : 'folder');
});
window.desktop.getDeviceInfo().then(info => {
  if (info?.username) {
    $('#avatar').title = `Windows 账户：${info.username}`;
    $('#avatar').setAttribute('aria-label', `Windows 账户：${info.username}`);
  }
});

// ---------- 右上角功能对接 ----------
function applyNetwork(n) {
  const b = $('#btn-network');
  b.classList.toggle('off', n.connected === false && !n.unknown);
  b.title = n.connected
    ? `已连接：${n.ssid || 'WLAN'}${n.signal != null ? `（信号 ${n.signal}%）` : ''} · 点击打开网络设置`
    : (n.unknown ? '网络状态暂不可用 · 点击打开网络设置' : 'WLAN 未连接 · 点击打开网络设置');
}
async function refreshNetwork() {
  // 复用主进程快捷状态缓存（主进程按可见性周期采集并推送），不再单独轮询
  const { net: n } = await window.desktop.getQuickState();
  applyNetwork(n);
}
refreshNetwork();
// 主进程 computeQuick 完成后推送结果：替代 30s 轮询，控制中心打开时同步刷新
window.desktop.onQuickState((s) => {
  applyNetwork(s.net);
  if (!$('#control-pop').hidden) controlCenter.applyQuick(s);
});
$('#btn-network').addEventListener('click', () => launch('ms-settings:network-wifi', '网络'));
$('#avatar').addEventListener('click', () => launch('ms-settings:yourinfo', '账户'));
$('#set-win-settings').addEventListener('click', () => launch('ms-settings:', 'Windows 设置'));

// ---------- Dock（常用区可自定义 + 右区=使用历史） ----------
const DOCK_MAX = 6; // 常驻应用上限（另加末尾全部应用键，共 7 项）
function dockFreqApps() {
  return uniqueApps(dockApps || pathsOf(appsData.dock), new Set(), DOCK_MAX);
}
// 历史 Dock：只显示最近 30 分钟内打开过的应用（最多 3 个）；过期的旧记录不常驻，0/1/2/3 自然变化
const HISTORY_WINDOW_MS = 30 * 60 * 1000;
function dockHistoryApps() {
  const known = knownPaths(), seen = new Set(), out = [], now = Date.now();
  for (const u of usageList) {
    if (out.length >= 3) break;
    if (!known.has(u.path) || seen.has(u.path) || !u.ts || now - u.ts > HISTORY_WINDOW_MS) continue;
    seen.add(u.path); out.push({ ...appByPath(u.path), ts: u.ts });
  }
  return out;
}
function formatHistoryTime(ts) {
  const d = new Date(ts), now = new Date();
  const time = `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`;
  const dayKey = (x) => `${x.getFullYear()}-${x.getMonth()}-${x.getDate()}`;
  const yesterday = new Date(now); yesterday.setDate(now.getDate() - 1);
  if (dayKey(d) === dayKey(now)) return `今天 ${time}`;
  if (dayKey(d) === dayKey(yesterday)) return `昨天 ${time}`;
  const date = d.getFullYear() === now.getFullYear() ? `${d.getMonth() + 1}月${d.getDate()}日` : `${d.getFullYear()}年${d.getMonth() + 1}月${d.getDate()}日`;
  return `${date} ${time}`;
}
function materializeDock() {
  if (!dockApps) dockApps = dockFreqApps().map(a => a.path);
}
function saveDock() { window.desktop.setSetting('dockApps', dockApps); }
function dockButton(app, zone) { // zone: 'freq' | 'usage'
  const b = document.createElement('button');
  b.className = 'dock-item';
  b.dataset.name = app.name;
  b.dataset.path = app.path;
  b.title = app.name + (zone === 'usage' && app.ts ? ` · 最近打开 ${formatHistoryTime(app.ts)}` : '');
  b.setAttribute('aria-label', b.title);
  fillIcon(b, app);
  b.addEventListener('click', () => launchApp(app));
  menuMod.bindLongPress(b, (e) => { e.stopPropagation(); showDockMenu(e, app, zone); });
  return b;
}
function showDockMenu(e, app, zone) {
  const items = [{ label: '打开', ico: 'play', fn: () => launchApp(app) }];
  if (zone === 'freq') {
    // 排序交给整理模式拖拽，右键只留高频动作
    items.push(
      { label: '自定义常驻 Dock', ico: 'view_grid', fn: () => openDrawer('dock') },
      { sep: true },
      { label: '从 Dock 移除', ico: 'delete', danger: true, fn: () => removeDockApp(app) },
    );
  } else {
    items.push({ sep: true }, { label: '不再显示', ico: 'delete', danger: true, fn: () => {
      window.desktop.removeUsage(app.path);
      usageList = usageList.filter(u => u.path !== app.path);
      buildDock(); buildHome();
      toast(`已从历史移除「${app.name}」`);
    } });
  }
  menuMod.showMenu(e.clientX, e.clientY, items);
}
function buildDockRecent() {
  // 历史区按时间独立展示，不参与首页固定区域去重
  const rec = $('#dock-recent');
  syncZone(rec, dockHistoryApps(), (app) => dockButton(app, 'usage'), (el, app) => {
    const title = app.name + (app.ts ? ` · 最近打开 ${formatHistoryTime(app.ts)}` : '');
    if (el.title !== title) { el.title = title; el.setAttribute('aria-label', title); }
  });
  rec.title = rec.children.length ? '最近 30 分钟打开的应用（最多 3 个）' : '';
  $('#dock-sep').hidden = !rec.children.length;
}
// 历史区只在项过期时需要定时刷新；数据变化已由 onUsageChanged 覆盖，不再每 30s 全量重建 DOM
let dockRecentTimer = null;
function scheduleDockRecent() {
  if (dockRecentTimer) { clearTimeout(dockRecentTimer); dockRecentTimer = null; }
  let next = Infinity;
  for (const a of dockHistoryApps()) if (a.ts) next = Math.min(next, a.ts + HISTORY_WINDOW_MS);
  if (!Number.isFinite(next)) return;
  dockRecentTimer = setTimeout(() => {
    dockRecentTimer = null;
    buildDockRecent();
    scheduleDockRecent();
  }, Math.max(1000, next - Date.now() + 500));
}
function buildDock() {
  const freq = $('#dock-freq');
  syncZone(freq, dockFreqApps(), (app) => dockButton(app, 'freq'));
  // 「全部应用」键恒在末尾（不带 data-path，拖拽排序时不会被当成可排序项）
  let all = freq.querySelector('.dock-all');
  if (!all) {
    all = document.createElement('button');
    all.className = 'dock-item dock-all';
    all.dataset.name = '全部应用';
    all.title = '全部应用（长按 / 右键打开桌面菜单）';
    all.innerHTML = icon('view_grid');
    all.addEventListener('click', () => openDrawer(false));
    // 右键复用桌面菜单，不单独维护一套入口
    menuMod.bindLongPress(all, (e) => { e.stopPropagation(); showBlankMenu(e.clientX, e.clientY); });
  }
  if (freq.lastElementChild !== all) freq.appendChild(all);
  buildDockRecent();
  scheduleDockRecent();
}
function addDockApp(app) {
  materializeDock();
  if (dockFreqApps().some(a => a.path === app.path)) { toast('已在常驻 Dock 中'); return false; }
  dockApps = pathsOf(dockFreqApps());
  if (dockApps.length >= DOCK_MAX) { toast(`常驻 Dock 最多 ${DOCK_MAX} 个，请先移除一个`); return false; }
  // 全局添加即移动：从其他首页固定区域移除，避免关闭选择器后仍出现重复入口
  if (folderCurrent().some(a => a.path === app.path)) {
    materializeFolder();
    folderList = folderList.filter(p => p !== app.path);
    window.desktop.setSetting('folderApps', folderList);
  }
  if (videoList().some(a => a.path === app.path)) {
    materializeVideoOrder();
    videoOrder = videoOrder.filter(p => p !== app.path);
    window.desktop.setSetting('videoApps', videoOrder);
  }
  dockApps.push(app.path);
  saveDock(); rebuildDesktop();
  toast(`已添加「${app.name}」到常驻 Dock`);
  return true;
}
function removeDockApp(app) {
  materializeDock();
  dockApps = pathsOf(dockFreqApps()).filter(p => p !== app.path);
  saveDock(); rebuildDesktop();
  toast(`已从常驻 Dock 移除「${app.name}」`);
  return true;
}

// ---------- 抽屉（搜索 + 三目标添加模式） ----------
const drawer = createDrawer({
  $, icon, zoneTitle, pathsOf, dockFreqApps, DOCK_MAX,
  getMusicApps: () => musicApps, knownPaths, folderApps, allApps, makeTile,
  clearMusicApp, setMusicApp, addAppToPage, addVideoApp,
  addDockApp, removeDockApp, addFolderApp, launchApp,
  markOpener, openPanelFocus, closePanelFocus, isOrganizing: () => organizing,
});
function buildDrawer() { return drawer.build(); }
function openDrawer(target) { return drawer.open(target); }
function closeDrawer() { return drawer.close(); }

// ---------- 全局搜索（Ctrl+K）已拆到 ./search.js（searchMod）----------

// ---------- 文件夹自定义 ----------
function addFolderApp(app) {
  materializeFolder();
  if (folderCurrent().some(a => a.path === app.path)) return toast(`已在「${zoneTitle('folder')}」中`);
  const current = folderCurrent();
  // 已满时列出当前文件夹应用，选一个替换；取消时不做任何改动
  if (current.length >= 9) {
    menuMod.showMenu(innerWidth / 2, innerHeight / 2, [
      ...current.map((old) => ({
        label: `替换「${old.name}」`, ico: 'add', fn: () => {
          detachFromOtherHome(app, 'folder');
          materializeFolder();
          folderList = pathsOf(folderCurrent()).map((p) => p === old.path ? app.path : p);
          window.desktop.setSetting('folderApps', folderList);
          rebuildDesktop();
          toast(`已用「${app.name}」替换「${old.name}」`);
        },
      })),
      { label: '取消', ico: 'close', fn: () => {} },
    ], { title: `${zoneTitle('folder')}已满（9 格）`, desc: `选择要替换为「${app.name}」的应用` });
    return;
  }
  detachFromOtherHome(app, 'folder');
  materializeFolder();
  folderList = pathsOf(folderCurrent()); // 隐藏重复项与卸载残留不占 9 格
  folderList.push(app.path);
  window.desktop.setSetting('folderApps', folderList);
  rebuildDesktop();
  toast(`已添加「${app.name}」到${zoneTitle('folder')}`);
}

// ---------- 图标矩阵卡 ----------
const FOLDERS = {
  video: { title: '影视', max: 9, backfill: false, match: ['PotPlayer', 'VLC', '爱奇艺', '腾讯视频', '芒果', '哔哩哔哩', 'bilibili', '优酷', 'KMPlayer'] },
  // 覆盖常见桌面/商店/网页封装的流媒体与本地播放器（findApp 为不区分大小写的名称子串匹配）
  music: { title: '音乐', max: 4, backfill: false, match: [
    '网易云', 'QQ音乐', '酷狗', '酷我', '咪咕音乐', '汽水音乐', '千千', '喜马拉雅',
    'Spotify', 'Apple Music', 'iTunes', 'YouTube Music', 'Tidal', 'Amazon Music', 'Deezer', 'SoundCloud',
    'MusicBee', 'foobar2000', 'AIMP', 'Winamp', 'Clementine', 'Strawberry', 'VLC', 'Media Player', 'Groove', 'Zune', 'Music',
  ] },
};
function folderApps(key) {
  const def = FOLDERS[key];
  const seen = new Set(); const out = [];
  for (const m of def.match) {
    const hit = findApp([m]);
    if (hit && !seen.has(hit.path)) { seen.add(hit.path); out.push(hit); }
    if (out.length >= def.max) break;
  }
  if (def.backfill) {
    for (const a of allApps()) {
      if (out.length >= def.max) break;
      if (!seen.has(a.path)) { seen.add(a.path); out.push(a); }
    }
  }
  return out;
}
// ---------- 页模型：首页 + 拓展页 ----------
const BUILTIN = [{ id: 'home', name: '首页' }];
let extPages = [];
let pageIdx = 0;
let lastSavedPage = -1;
const pages = () => [...BUILTIN, ...extPages];
const currentExt = () => pageIdx >= BUILTIN.length ? extPages[pageIdx - BUILTIN.length] : null;

function savePages() { window.desktop.setPages(extPages); }
function renderDots() {
  const bar = $('#scene-bar');
  bar.innerHTML = '';
  const pill = document.createElement('div');
  pill.id = 'scene-pill';
  bar.appendChild(pill);
  pages().forEach((p, i) => {
    const d = document.createElement('button');
    d.className = 'scene-dot' + (i === pageIdx ? ' active' : '');
    d.title = p.name + (i >= BUILTIN.length ? '（长按 / 右键管理）' : '');
    d.addEventListener('click', () => switchPage(i));
    if (i >= BUILTIN.length) {
      menuMod.bindLongPress(d, (e) => {
        const p = pages()[i];
        menuMod.showMenu(e.clientX, e.clientY, [
          { label: '重命名', ico: 'more', fn: () => menuMod.showPrompt(e.clientX, e.clientY - 60, p.name, (v) => { if (v) { p.name = v; savePages(); renderDots(); renderExt(); toast('已重命名'); } }) },
          { label: '删除拓展页', ico: 'delete', danger: true, fn: () => {
            menuMod.showConfirm(e.clientX, e.clientY, {
              title: '删除拓展页', desc: `「${p.name}」中的应用快捷方式将被移除。`, ok: '删除', danger: true,
              fn: () => {
                extPages.splice(i - BUILTIN.length, 1);
                savePages();
                switchPage(Math.min(pageIdx, pages().length - 1));
              },
            });
          } },
        ]);
      });
    }
    pill.appendChild(d);
  });
  const add = document.createElement('button');
  add.id = 'scene-add';
  add.title = '新建拓展页';
  add.innerHTML = icon('add');
  add.addEventListener('click', addExtPage);
  // 「+」与页码圆点同组：去掉常驻玻璃圆底，悬停时再浮出淡底
  pill.appendChild(add);
}
function addExtPage() {
  let n = extPages.length + 1;
  while (extPages.some(p => p.name === '拓展 ' + n)) n++; // 删除中间页后避免重名
  extPages.push({ id: 'p' + Date.now(), name: '拓展 ' + n, apps: [] });
  savePages();
  switchPage(pages().length - 1);
}
function renderExt() {
  const p = currentExt();
  const grid = $('#ext-grid');
  grid.innerHTML = '';
  if (!p) return;
  for (const path of p.apps) {
    const app = appByPath(path);
    const cell = document.createElement('div');
    cell.className = 'ext-cell';
    cell.dataset.path = path;
    const b = document.createElement('button');
    b.className = 'ext-app';
    b.title = app.name + '（长按 / 右键打开菜单）';
    b.appendChild(makeTile(app));
    b.addEventListener('click', () => launchApp(app));
    menuMod.bindLongPress(cell, (e) => {
      menuMod.showMenu(e.clientX, e.clientY, [
        { label: '打开', ico: 'play', fn: () => launchApp(app) },
        { label: '从拓展页移除', ico: 'delete', danger: true, fn: () => {
          p.apps = p.apps.filter(x => x !== path);
          savePages(); renderExt();
          toast(`已移除「${app.name}」`);
        } },
      ]);
    });
    cell.appendChild(b);
    const s = document.createElement('span');
    s.textContent = app.name;
    cell.appendChild(s);
    grid.appendChild(cell);
  }
  if (!p.apps.length) {
    // 空态：只留一个大虚线加号 + 四个字；右上角添加按钮隐藏，不重复两个入口；grid 本身仍是拖放热区
    const empty = document.createElement('div');
    empty.id = 'ext-empty';
    empty.className = 'ext-empty';
    const add = document.createElement('button');
    add.type = 'button'; add.className = 'ext-empty-add';
    add.title = '添加应用';
    add.innerHTML = `<span class="ext-empty-plus">${icon('add')}</span><span class="ext-empty-label">添加应用</span>`;
    add.addEventListener('click', () => openDrawer('page'));
    empty.appendChild(add);
    grid.appendChild(empty);
  }
  const addBtn = $('#ext-add-btn');
  if (addBtn) addBtn.hidden = !p.apps.length;
}
{
  const extAddBtn = $('#ext-add-btn');
  if (extAddBtn) extAddBtn.addEventListener('click', () => openDrawer('page'));
}
function addAppToPage(app) {
  const p = currentExt();
  if (!p) return;
  if (!p.apps.includes(app.path)) p.apps.push(app.path);
  savePages(); renderExt();
  toast(`已添加「${app.name}」`);
}
function switchPage(i) {
  const n = pages().length;
  savePageFocus(pageIdx); // 记住离开页的焦点，回来时恢复
  // 场景滑动方向：向前翻页从右侧入，向后翻页从左侧入
  const dir = i >= pageIdx ? 1 : -1;
  pageIdx = ((i % n) + n) % n;
  const scenes = $('#scenes');
  if (scenes) scenes.style.setProperty('--scene-dir', String(dir));
  const id = pageIdx < BUILTIN.length ? BUILTIN[pageIdx].id : 'ext';
  document.body.classList.toggle('page-ext', id === 'ext'); // 仅拓展页显示右上小玻璃时钟；首页及未来其他内置页不受影响
  $$('.scene').forEach(s => s.classList.toggle('active', s.dataset.scene === id));
  if (id === 'ext') renderExt();
  renderDots();
  restorePageFocus(pageIdx);
  if (pageIdx !== lastSavedPage) { lastSavedPage = pageIdx; window.desktop.setSetting('lastPage', pageIdx); }
}

// ---------- 非卡片区域左右滑动切页（跟手位移 + 过界阻尼 + 松手弹性切入/回弹） ----------
let drag = null;
// 过界 160px 后按 .28 阻尼继续位移，松手新页按方向以 48px + 轻缩放弹性入场
const rubberX = (dx) => { const a = Math.abs(dx), lim = 160; return Math.sign(dx) * (a <= lim ? a : lim + (a - lim) * .28); };
document.addEventListener('pointerdown', (e) => {
  if (e.button !== 0) return;
  if (organizing || dragSess) return; // 整理态由拖拽引擎接管，不触发切页
  if (anyPanelOpen()) return; // 弹层是模态：打开时不响应切页手势
  if (e.target.closest('#dock, button, input, select, .mini-btn, .ext-cell, #drawer, #settings')) return;
  drag = { x: e.clientX, dx: 0, idx: pageIdx, v: 0, ts: performance.now(), moved: false, scene: null, src: e.target, pid: e.pointerId };
});
document.addEventListener('pointermove', (e) => {
  if (!drag || e.pointerId !== drag.pid) return;
  const now = performance.now(), dx = e.clientX - drag.x;
  drag.v = drag.v * .6 + ((dx - drag.dx) / Math.max(1, now - drag.ts)) * .4; // 轻扫速度（px/ms）
  drag.dx = dx; drag.ts = now;
  if (!drag.moved && Math.abs(dx) > 6) { drag.moved = true; drag.scene = $('.scene.active'); drag.scene?.classList.remove('swipe-settle'); }
  if (drag.moved && drag.scene) drag.scene.style.transform = `translate3d(${rubberX(dx)}px, 0, 0)`;
});
function endSwipe(commit) {
  const d = drag; drag = null;
  const s = d && d.scene;
  if (!s) return;
  if (d.moved && Math.abs(d.dx) > 12) menuMod.guardClick(d.src); // 横向拖动后松手不触发卡片 click
  const settle = () => { s.classList.add('swipe-settle'); s.style.transform = ''; setTimeout(() => s.classList.remove('swipe-settle'), 460); };
  if (!commit || performance.now() - lastDragTs < 350) { settle(); return; } // 取消 / 刚拖完卡片排序
  if (Math.abs(d.dx) > 60 || Math.abs(d.v) > .35) {
    s.style.transform = ''; // 旧页立即归位并隐藏，新页由 scene-in 方向滑入
    switchPage(d.idx + (d.dx < 0 ? 1 : -1));
    return;
  }
  settle();
}
document.addEventListener('pointerup', (e) => { if (drag && e.pointerId !== drag.pid) return; endSwipe(true); });
document.addEventListener('pointercancel', (e) => { if (drag && e.pointerId !== drag.pid) return; endSwipe(false); });
addEventListener('blur', () => { if (drag) endSwipe(false); }); // 指针移出窗口 / 失焦兜底，避免场景停在半路
let wheelLock = 0;
document.addEventListener('wheel', (e) => {
  if (anyPanelOpen()) return; // 弹层打开时不切页
  if (Math.abs(e.deltaX) > 40 && Math.abs(e.deltaX) > Math.abs(e.deltaY)) {
    const now = Date.now();
    if (now - wheelLock > 600) { wheelLock = now; switchPage(pageIdx + (e.deltaX > 0 ? 1 : -1)); }
  }
}, { passive: true });

// ---------- 卡片动作 ----------
function homeLayoutIsDefault() {
  const l = currentHomeLayout();
  if (l.length !== HOME_DEFAULT_LAYOUT.length) return false;
  return l.every((c, i) => {
    const d = HOME_DEFAULT_LAYOUT[i];
    return c.id === d.id && c.type === d.type && (c.zone || '') === (d.zone || '')
      && (c.title || '') === (d.title || ''); // 改名也算布局已修改，空白菜单要能恢复默认
  });
}
function removeHomeCard(id, title) {
  const layout = currentHomeLayout();
  if (layout.length <= 1) { toast('首页至少保留一张卡片'); return; }
  homeLayout = layout.filter(c => c.id !== id).map(c => ({ ...c }));
  window.desktop.setSetting('homeLayout', homeLayout);
  buildHome();
  toast(`已删除「${title}」，可在设置中恢复默认布局`);
}
function renameFolderCard(card, x, y) {
  const id = card.dataset.cardId;
  const desc = currentHomeLayout().find(c => c.id === id);
  if (!desc) return;
  menuMod.showPrompt(x, y, desc.title || folderCardTitle(card), (v) => {
    const name = v.replace(/[\u0000-\u001f\u007f]/g, '').trim().slice(0, 12);
    if (!name) return;
    homeLayout = currentHomeLayout().map(c => (c.id === id ? { ...c, title: name } : { ...c }));
    window.desktop.setSetting('homeLayout', homeLayout);
    buildHome();
    toast('已重命名');
  });
}
// 音乐卡子项：当前可被自动匹配的音乐应用（与「更换音乐应用」抽屉同源），末项保留完整选择器
function musicAppMenuChildren() {
  const pick = { label: '在全部应用中选取…', ico: 'view_grid', fn: () => openDrawer('music') };
  const cur = currentMusicApp();
  const list = folderApps('music').map(a => ({
    label: a.name, ico: 'play',
    svg: cur && cur.path === a.path ? icon('allread') : '',
    fn: () => setMusicApp(a),
  }));
  return list.length ? [...list, { sep: true }, pick] : [pick];
}
// 文件夹卡子项：列出当前已放入的应用，支持一键移除，末项保留完整管理面板
function folderCardMenuChildren(card) {
  const zone = card.dataset.zone === 'video' ? 'video' : 'folder';
  const openManager = { label: '打开应用管理面板…', ico: 'view_grid', fn: () => openDrawer(zone) };
  const list = (zone === 'video' ? videoList() : folderCurrent()).map(a => ({
    label: a.name, ico: 'delete', danger: true,
    fn: () => {
      if (zone === 'video') removeVideoApp(a);
      else {
        materializeFolder();
        folderList = folderList.filter(p => p !== a.path);
        window.desktop.setSetting('folderApps', folderList);
        rebuildDesktop();
        toast(`已从「${folderCardTitle(card)}」移除「${a.name}」`);
      }
    },
  }));
  return list.length ? [...list, { sep: true }, openManager] : [openManager];
}
function openHomeCardMenu(card, e) {
  if (e.target.closest('.mini-btn')) return; // 图标有自己的菜单
  const type = card.dataset.cardType;
  const title = type === 'music' ? '音乐卡' : (folderCardTitle(card) + '文件夹');
  const items = [];
  if (type === 'music') {
    const m = currentMusicApp();
    items.push(
      { label: m ? `打开 ${m.name}` : '打开 Windows 音乐库', ico: 'play', fn: () => musicMod.openMusicHome() },
      { label: '更换音乐应用…', ico: 'view_grid', fn: () => openDrawer('music'), children: musicAppMenuChildren },
    );
    if (musicApps && musicApps.length) items.push({ label: '恢复自动匹配', ico: 'refresh', fn: clearMusicApp });
    items.push({ sep: true });
  } else {
    items.push(
      { label: `管理「${title}」应用`, ico: 'add', fn: () => openDrawer(card.dataset.zone === 'video' ? 'video' : 'folder'),
        children: () => folderCardMenuChildren(card) },
      { label: '重命名文件夹', ico: 'more', fn: () => renameFolderCard(card, e.clientX, e.clientY - 60) },
      { sep: true },
    );
  }
  items.push({ label: '删除卡片', ico: 'delete', danger: true, fn: () => removeHomeCard(card.dataset.cardId || 'music', title) });
  menuMod.showMenu(e.clientX, e.clientY, items);
}
function bindHomeCardMenu(card) {
  if (card.dataset.menuBound === '1') return;
  card.dataset.menuBound = '1';
  menuMod.bindLongPress(card, (e) => openHomeCardMenu(card, e));
  if (card.dataset.cardType === 'music') {
    // 音乐卡播放/暂停/切歌按钮共用卡片长按菜单，同时获得遥控器短按激活语义
    for (const sel of ['#music-play', '#music-prev', '#music-next']) {
      const btn = card.querySelector(sel);
      if (btn) menuMod.bindLongPress(btn, (e) => openHomeCardMenu(card, e));
    }
  }
}

// ---------- 追光光标 ----------
const cardLight = createCardLight();
const cursorGlow = createCursorGlow($('#cursor-glow'), {
  onMove: (x, y) => cardLight.point(x, y),
  onHide: () => cardLight.clear(),
});

// ---------- 设置面板（三分类导航）已拆到 ./settings.js（settings）----------
const settings = createSettings({ $, toast, setLyricsEnabled: musicMod.setLyricsEnabled, showConfirm: menuMod.showConfirm, enterOrganize, restoreAllCards, applyTimeWeather, openSearch: () => searchMod.open(), cardLight, cursorGlow });
$('#btn-search').addEventListener('click', () => searchMod.open());

// ---------- 控制中心已拆到 ./control-center.js（controlCenter）----------
const controlCenter = createControlCenter({ $, settings });
// ---------- 全局搜索（Ctrl+K）已拆到 ./search.js（searchMod）；依赖 pages / settings / controlCenter，故在其后创建 ----------
const searchMod = createSearch({ $, icon, pages, closeMenu: menuMod.closeMenu, enterOrganize, restoreAllCards, makeTile, allApps, launchApp,
                                 zoneTitle, openDrawer, closeDrawer, addExtPage, switchPage, settings, controlCenter });

// ---------- 键盘导航 / 遥控器按键语义 ----------
// capture 阶段接管键盘：抢在元素自身 keydown 之前，避免 Enter 被提前当短按执行
document.addEventListener('keydown', (e) => {
  // Ctrl/⌘ + K：全局搜索（任何状态下都可唤起，再按一次关闭）
  if ((e.ctrlKey || e.metaKey) && !e.altKey && e.key.toLowerCase() === 'k') {
    e.preventDefault();
    if ($('#search-pop').hidden) { menuMod.closeMenu(); searchMod.open(); } else searchMod.close();
    return;
  }
  // 搜索面板打开时优先接管 ↑↓ / Enter：结果列表高亮循环，输入法组词期间放行
  if (!$('#search-pop').hidden && searchMod.handleKey(e)) return;
  if (menuMod.isMenuOpen()) { if (!menuMod.handleMenuKey(e)) e.preventDefault(); return; }
  if (e.key === 'ContextMenu' || (e.shiftKey && e.key === 'F10')) { // 菜单键 / Shift+F10：焦点元素 / 输入框 / 桌面空白
    e.preventDefault();
    const ae0 = document.activeElement;
    if (ae0 && menuMod.isTextEditable(ae0)) {
      const r0 = ae0.getBoundingClientRect();
      menuMod.showEditMenu(r0.left + r0.width / 2, r0.bottom, ae0);
      return;
    }
    const el = ae0?.closest?.('[data-tv-menu]');
    if (el && el.__tvMenu) menuMod.fireMenu(el, menuMod.menuEvent(el));
    else showBlankMenu(innerWidth / 2, innerHeight / 2);
    return;
  }
  const ae = document.activeElement;
  const tag = ae?.tagName;
  // Esc 先于输入控件放行：抽屉搜索框里按 Esc 也应关闭弹层
  if (e.key === 'Escape') {
    if (organizing) { exitOrganize(); return; } // 返回键：完成整理
    const hadPanel = anyPanelOpen();
    closeDrawer(); settings.close(); controlCenter.close({ immediate: true }); searchMod.close();
    // 返回键：无弹层时从拓展页回到首页（遥控器 Back 语义）
    if (!hadPanel && pageIdx > 0) switchPage(0);
    return;
  }
  // 确认键长按 = OK 键长按：800ms 进整理模式并弹编辑菜单；短按则原样激活
  if ((e.key === 'Enter' || e.key === ' ') && !e.repeat && !keyHold) {
    const el = document.activeElement?.closest?.('[data-tv-menu]');
    if (el) {
      e.preventDefault(); e.stopPropagation();
      const h = { el, fired: false, t: 0 };
      h.t = setTimeout(() => {
        h.fired = true; keyHold = null;
        enterOrganize(true);
        menuMod.fireMenu(el, menuMod.menuEvent(el));
      }, LONG_MS);
      keyHold = h;
      return;
    }
  }
  if (e.key === 'PageDown' || e.key === 'PageUp') {
    if (anyPanelOpen()) return; // 弹层是模态：打开时不切页
    e.preventDefault(); switchPage(pageIdx + (e.key === 'PageDown' ? 1 : -1)); return;
  }
  if (e.key === 'Home' && !anyPanelOpen() && tag !== 'INPUT' && tag !== 'TEXTAREA') {
    e.preventDefault(); switchPage(0); return;
  }
  // 方向键 = 遥控器空间导航（焦点引擎按几何位置就近移动）
  if (['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown'].includes(e.key)) {
    const type = (ae?.type || '').toLowerCase();
    const horiz = e.key === 'ArrowLeft' || e.key === 'ArrowRight';
    // 这些控件保留原生按键：左右移动光标 / 下拉选值 / 滑杆调值
    if (tag === 'SELECT' || tag === 'TEXTAREA') return;
    if (tag === 'INPUT' && type === 'range' && horiz) return;
    if (tag === 'INPUT' && !['range', 'checkbox', 'radio', 'button', 'submit'].includes(type) && horiz) return;
    if (moveFocus(e.key.slice(5).toLowerCase())) e.preventDefault();
  }
}, true);

document.addEventListener('keyup', (e) => {
  if (!keyHold || (e.key !== 'Enter' && e.key !== ' ')) return;
  const h = keyHold; keyHold = null;
  clearTimeout(h.t);
  if (!h.fired) menuMod.activateTv(h.el); // 短按确认键 = 原样打开
});

// ---------- 启动 ----------
// 启动时间线：宿主凭 skeleton 信号决定首次显示时机，各阶段耗时随信号回传，
// 由宿主写进 native-host.log，用于判断耗时落在资源请求还是脚本执行。
const bootStats = {};
const bootMark = (k) => { if (!(k in bootStats)) bootStats[k] = Math.round(performance.now()); };
const bootReport = (stage) => {
  try {
    const probe = window.__bootProbe;
    const extra = probe ? { probe: probe.marks, res: probe.resources() } : {};
    window.desktop.bootStage?.(stage, { ...bootStats, ...extra });
  } catch (_) {}
};

// 壁纸是否已解码可见：只显示默认渐变底的骨架会给用户"先纯色再跳壁纸"的观感
function wallpaperDecoded(timeoutMs = 600) {
  const node = document.querySelector('#wallpaper > img, #wallpaper > video, #wallpaper > svg');
  if (!node) {
    // 壁纸数据尚未返回：等到 ready 事件或超时；sync 先插入节点再派发事件，无节点时事件必未发出
    return new Promise((resolve) => {
      const t = setTimeout(() => resolve(false), timeoutMs);
      addEventListener('wallpaper-ready', () => { clearTimeout(t); resolve(true); }, { once: true });
    });
  }
  // 默认壁纸是内联 <svg>：插入即同步可见，没有 decode/loadeddata 过程；调用方之后的双 rAF 已保证上屏
  if (node instanceof SVGSVGElement) return Promise.resolve(true);
  if (node.tagName === 'VIDEO') {
    if (node.readyState >= 2) return Promise.resolve(true);
    return new Promise((resolve) => {
      node.addEventListener('loadeddata', () => resolve(true), { once: true });
      node.addEventListener('error', () => resolve(false), { once: true });
      setTimeout(() => resolve(false), timeoutMs);
    });
  }
  if (node.complete && node.naturalWidth) return Promise.resolve(true);
  const loaded = node.decode
    ? node.decode().then(() => true, () => false)
    : new Promise((resolve) => {
        node.addEventListener('load', () => resolve(true), { once: true });
        node.addEventListener('error', () => resolve(false), { once: true });
      });
  return Promise.race([loaded, new Promise((resolve) => setTimeout(() => resolve(false), timeoutMs))]);
}

(async () => {
  bootMark('app_js');
  // 四项读取互不依赖：先并行发起 IPC，再按原顺序 await/打点，避免本地往返串行叠加
  const cfgP = window.desktop.getConfig();
  const usageP = window.desktop.getUsage();
  const appsP = loadApps();
  const settingsP = window.desktop.getSettings();
  const cfg = await cfgP;
  bootMark('config');
  usageList = await usageP;
  extPages = cfg.pages || [];
  homeLayout = Array.isArray(cfg.homeLayout) && cfg.homeLayout.length ? cfg.homeLayout : cloneDefaultLayout();
  dockApps = cfg.dockApps || null;
  folderList = cfg.folderApps || null;
  videoOrder = cfg.videoApps || null;
  musicApps = cfg.musicApps || null;
  appsData = await appsP;
  bootMark('apps');
  const st = await settingsP;
  window.__settingsSnapshot = st;   // 供外部取证读取（同 __bootProbe），不影响渲染
  bootMark('settings');
  settings.apply(st);
  settings.populate(st);
  // 页脚版本号以主进程为准（HTML 里只是兜底初值），避免与 package.json 漂移
  window.desktop.getVersion?.().then((v) => {
    const foot = $('#settings-foot');
    if (v && foot) foot.textContent = 'v' + v;
  }).catch(() => {});
  startWeatherCycle(); // 卡片可见才启动天气刷新循环（已删除则不联网）
  // 先用占位图标出首屏，不等图标提取；首屏构建异常不得中断后续的翻页与图标兜底
  try { buildDock(); buildDrawer(); buildHome(); }
  catch (e) { console.error('[home] initial build failed:', e); }
  const initialPage = Math.min(cfg.lastPage || 0, pages().length - 1);
  lastSavedPage = initialPage; // 启动读到的值不需要回写：避免每次启动都多一次 lastPage 写盘，也避免与正在写入的其他设置抢合批
  switchPage(initialPage);
  bootMark('built');

  // 首屏骨架就绪 = 壁纸已解码 + 卡片占位与基本布局已绘制 + 至少上屏一帧。
  // 仅作为启动观测点上报（窗口显示时机由宿主 nav_done 控制，skeleton 不会提前显示窗口）。
  const wallpaperOk = await wallpaperDecoded();
  bootStats.wallpaper = wallpaperOk;
  await new Promise((r) => requestAnimationFrame(() => requestAnimationFrame(r)));
  bootMark('skeleton');
  bootReport('skeleton');
  // 首个核心交互可用：骨架之后的下一帧，事件监听与 bridge 通道均已生效
  requestAnimationFrame(() => {
    bootMark('interactive');
    bootReport('interactive');
  });

  // 图标兜底：主进程的 get-icons 会等到提取结束才返回，因此不依赖一次性的 icons-ready 广播是
  // 否被错过（缓存命中时它可能早于页面注册监听）；syncZoneIcons 只替换图标本体，重复调用无副作用
  const iconsDone = window.desktop.getIcons().then((map) => {
    bootMark('icons');
    if (!map || !Object.keys(map).length) return;
    icons = map;
    syncZoneIcons();
    buildHome();
  }).catch(() => {});

  // 完整首屏：字体与图标都到位（任一迟迟未到也不让日志没有结论，4s 兜底）
  let fullReported = false;
  const reportFull = () => {
    if (fullReported) return;
    fullReported = true;
    bootMark('full');
    bootReport('full');
  };
  const fontsReady = document.fonts && document.fonts.ready
    ? document.fonts.ready.then(() => bootMark('fonts')).catch(() => {})
    : Promise.resolve();
  Promise.all([fontsReady, iconsDone]).then(reportFull, reportFull);
  setTimeout(reportFull, 4000);

  // 首帧的应用列表来自磁盘缓存（宿主不再在消息循环之前同步扫描），启动后后台重扫会校正它。
  // 只有真的变了宿主才会推 apps-updated：换列表 + 增量补图标 + 重建抽屉，不动桌面主布局（避免无谓重排）。
  if (window.desktop.onAppsUpdated) {
    window.desktop.onAppsUpdated(async () => {
      try {
        appsData = await loadApps();
        if ($('#drawer') && !$('#drawer').hidden) buildDrawer();
        const map = await window.desktop.getIcons();
        if (map && Object.keys(map).length) { icons = map; syncZoneIcons(); buildHome(); }
        console.log('[apps] list refreshed after background rescan');
      } catch (e) { console.error('[apps] refresh failed:', e && e.message); }
    });
  }
})();
