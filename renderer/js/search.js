// 全局搜索（Ctrl+K）：快捷入口 + 应用 / 功能 / 页面
// 通过依赖注入访问主模块状态与动作；data.js / focus.js 是叶子模块，直接 import。
// 2026-01-01 从 app.js 搬出（原 L1367-1574）：函数体逐字节保持，仅整体缩进 2 格。
import { launch } from './data.js';
import { markOpener, openPanelFocus, closePanelFocus } from './focus.js';

export function createSearch(deps) {
  const { $, icon, pages, closeMenu, enterOrganize, restoreAllCards, makeTile, allApps, launchApp, zoneTitle,
            openDrawer, closeDrawer, addExtPage, switchPage, settings, controlCenter } = deps;
  // ---------- 全局搜索（Ctrl+K）：快捷入口 + 应用 / 功能 / 页面 ----------
  // 命令面板式：空查询只给 4 个快捷入口；输入后单行结果分组，↑↓ 切换高亮，Enter 执行，Esc 关闭
  // 搜索行图标：与 sketch 一致的 1.8px 描边系统图标（避免实心字形的重量感）
  const SICON = {
    apps: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8"><rect x="4" y="4" width="6.6" height="6.6" rx="1.6"/><rect x="13.4" y="4" width="6.6" height="6.6" rx="1.6"/><rect x="4" y="13.4" width="6.6" height="6.6" rx="1.6"/><rect x="13.4" y="13.4" width="6.6" height="6.6" rx="1.6"/></svg>',
    sliders: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><path d="M4 8h10M18 8h2M4 16h2M10 16h10"/><circle cx="16" cy="8" r="2.1"/><circle cx="8" cy="16" r="2.1"/></svg>',
    windows: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8"><rect x="3.5" y="3.5" width="7.6" height="7.6" rx="1.2"/><rect x="12.9" y="3.5" width="7.6" height="7.6" rx="1.2"/><rect x="3.5" y="12.9" width="7.6" height="7.6" rx="1.2"/><rect x="12.9" y="12.9" width="7.6" height="7.6" rx="1.2"/></svg>',
    wifi: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><path d="M2.5 9a15 15 0 0 1 19 0M5.5 12.5a10 10 0 0 1 13 0M8.5 16a5 5 0 0 1 7 0"/><circle cx="12" cy="19.2" r="1.05" fill="currentColor" stroke="none"/></svg>',
    image: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="3.5" y="4.5" width="17" height="15" rx="2.4"/><circle cx="9" cy="10" r="1.5"/><path d="M4.5 17l4.3-4.3 3 3L15 11.5l4.5 4.5"/></svg>',
    move: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M12 3v18M3 12h18M9 6l3-3 3 3M9 18l3 3 3-3M6 9l-3 3 3 3M18 9l3 3-3 3"/></svg>',
    monitor: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><rect x="3" y="4.5" width="18" height="12.5" rx="2"/><path d="M9 21h6M12 17v4"/></svg>',
    layers: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round"><path d="M12 3l9 5-9 5-9-5 9-5z"/><path d="M3 13l9 5 9-5"/></svg>',
  };
  // 常用功能保留多处便捷入口（搜索里直接搜到 Windows 设置 / 网络 / 蓝牙 / 护眼），
  // 只精简排版，不压缩常用目标的到达路径
  const SEARCH_ACTIONS = [
    { title: 'MateTV 设置', ico: 'settings', kw: '设置 桌面 外观 毛玻璃 指针 光晕 追光 开机自启 隐私', fn: () => settings.open() },
    { title: 'Windows 设置', ico: 'windows', kw: 'windows 系统 设置', fn: () => launch('ms-settings:', 'Windows 设置') },
    { title: '网络设置', ico: 'wifi', kw: 'wlan wifi 无线 网络', fn: () => launch('ms-settings:network-wifi', '网络') },
    { title: '蓝牙设置', ico: 'bt', kw: '蓝牙 设备 bt', fn: () => launch('ms-settings:bluetooth', '蓝牙') },
    { title: '夜间光', ico: 'eye', kw: '护眼 夜间 亮度 眼睛', fn: () => launch('ms-settings:nightlight', '夜间光') },
    { title: '更换壁纸…', ico: 'image', kw: '壁纸 背景 图片 视频 桌面', fn: () => window.desktop.pickWallpaper() },
    { title: '整理桌面', ico: 'move', kw: '整理 桌面 编辑 布局 排序', fn: () => enterOrganize() },
    { title: '全部应用', ico: 'apps', kw: '应用 全部 列表 安装', fn: () => openDrawer(false) },
    { title: '新建拓展屏', ico: 'add', kw: '拓展 屏 页面 新建 添加', fn: () => addExtPage() },
    { title: '控制中心', ico: 'sliders', kw: '控制 中心 音量 亮度 快捷', fn: () => controlCenter.open() },
    { title: `管理${zoneTitle('folder')}文件夹`, ico: 'folder', kw: '文件夹 常用 管理', fn: () => openDrawer('folder') },
    { title: '恢复默认壁纸', ico: 'refresh', kw: '壁纸 恢复 默认 背景', fn: () => window.desktop.clearWallpaper() },
    { title: '显示原桌面', ico: 'monitor', kw: '原桌面 windows 最小化', fn: () => window.desktop.showOriginalDesktop() },
    { title: '恢复默认首页布局', ico: 'refresh', kw: '卡片 恢复 删除 首页 布局', fn: () => restoreAllCards() },
  ];
  const SEARCH_ORDER = ['应用', '功能', '页面'];
  const SEARCH_HOT = ['MateTV 设置', '更换壁纸…', '整理桌面', '全部应用'];
  // 与 sketch 搜索组件一致的细线图标（描边而非实心字形）
  const ICO_LINE_SEARCH = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><circle cx="11" cy="11" r="7"/><path d="M20 20l-3.5-3.5"/></svg>';
  let searchQuery = '', searchIdx = -1;

  const norm = (s) => (s || '').toLowerCase();
  function appendHighlight(parent, text, q) {
    if (!q) { parent.textContent = text; return; }
    const src = text.toLowerCase();
    let from = 0, idx = src.indexOf(q, from);
    if (idx < 0) { parent.textContent = text; return; }
    while (idx >= 0) {
      if (idx > from) parent.appendChild(document.createTextNode(text.slice(from, idx)));
      const m = document.createElement('mark');
      m.textContent = text.slice(idx, idx + q.length);
      parent.appendChild(m);
      from = idx + q.length;
      idx = src.indexOf(q, from);
    }
    if (from < text.length) parent.appendChild(document.createTextNode(text.slice(from)));
  }
  function searchGroup(title) {
    const d = document.createElement('div');
    d.className = 'search-group-title';
    d.textContent = title;
    $('#search-body').appendChild(d);
  }
  const searchItems = () => [...document.querySelectorAll('#search-body .search-item')];
  function setSearchActive(i, scroll = true) {
    const list = searchItems();
    if (!list.length) { searchIdx = -1; return; }
    searchIdx = ((i % list.length) + list.length) % list.length;
    list.forEach((el, k) => el.classList.toggle('is-active', k === searchIdx));
    if (scroll) list[searchIdx].scrollIntoView({ block: 'nearest' });
  }
  // 搜索面板打开时的键盘语义：输入框保持焦点，↑↓ 在结果间循环高亮，Enter 执行高亮项
  function handleSearchKey(e) {
    if (e.isComposing || e.keyCode === 229) return false; // 输入法选词优先
    const key = e.key;
    if (key !== 'ArrowDown' && key !== 'ArrowUp' && key !== 'Enter') return false;
    const list = searchItems();
    if (key === 'Enter') {
      if (!list.length) return false; // 空查询/无结果：把 Enter 留给快捷入口与默认行为
      e.preventDefault(); e.stopPropagation();
      list[Math.max(0, searchIdx)]?.click();
      return true;
    }
    if (!list.length) return false; // 快捷入口/空态：保留默认方向键导航
    e.preventDefault(); e.stopPropagation();
    setSearchActive(searchIdx + (key === 'ArrowDown' ? 1 : -1));
    return true;
  }
  function addSearchItem({ title, app, ico, q, fn }) {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'search-item';
    b.tabIndex = -1; // 焦点留在输入框，由 ↑↓/Enter 驱动
    if (app) b.appendChild(makeTile(app));
    else {
      const s = document.createElement('span');
      s.className = 'si-ico';
      s.innerHTML = SICON[ico] || icon(ico || 'more');
      b.appendChild(s);
    }
    const t = document.createElement('span');
    t.className = 'si-title';
    appendHighlight(t, title, q);
    b.appendChild(t);
    b.addEventListener('click', () => { closeSearch(); fn(); });
    b.addEventListener('pointerenter', () => {
      const i = searchItems().indexOf(b);
      if (i >= 0) setSearchActive(i, false);
    });
    $('#search-body').appendChild(b);
  }
  // 空查询：一行 4 个快捷入口，不放长列表与说明文案
  function renderQuickEntries(body) {
    const grid = document.createElement('div');
    grid.className = 'search-quick-grid';
    for (const title of SEARCH_HOT) {
      const a = SEARCH_ACTIONS.find(x => x.title === title);
      if (!a) continue;
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'search-quick';
      const ic = document.createElement('span');
      ic.className = 'sq-ico';
      ic.innerHTML = SICON[a.ico] || icon(a.ico || 'more');
      const lb = document.createElement('span');
      lb.textContent = a.title;
      b.append(ic, lb);
      b.addEventListener('click', () => { closeSearch(); a.fn(); });
      grid.appendChild(b);
    }
    body.appendChild(grid);
  }
  // 页面分组：首页兼容“主页 / home”等口语
  function searchPageItems(q) {
    return pages().map((p, i) => ({ p, i })).filter(({ p, i }) => !q
      || p.name.toLowerCase().includes(q)
      || (i === 0 && (['首页', '主页', 'home'].some(k => k.includes(q) || q.includes(k)))));
  }
  function renderSearch() {
    const body = $('#search-body');
    body.innerHTML = '';
    body.scrollTop = 0;
    const raw = searchQuery.trim();
    const q = norm(raw);
    if (!q) {
      searchIdx = -1;
      renderQuickEntries(body);
      return;
    }

    const apps = allApps().filter(a => a.name.toLowerCase().includes(q)).slice(0, 6);
    const acts = SEARCH_ACTIONS.filter(a => `${a.title} ${a.kw}`.toLowerCase().includes(q)).slice(0, 6);
    const pgs = searchPageItems(q).slice(0, 4);
    const groups = { 应用: apps, 功能: acts, 页面: pgs };

    if (!apps.length && !acts.length && !pgs.length) {
      searchIdx = -1;
      const emp = document.createElement('div');
      emp.id = 'search-empty';
      const ic = document.createElement('div');
      ic.className = 'se-ico';
      ic.innerHTML = ICO_LINE_SEARCH;
      const t = document.createElement('div');
      t.textContent = `没有找到「${raw}」`;
      const sub = document.createElement('div');
      sub.className = 'se-sub';
      sub.textContent = '换个应用名或功能关键词试试';
      emp.append(ic, t, sub);
      body.appendChild(emp);
      return;
    }

    for (const g of SEARCH_ORDER) {
      const list = groups[g];
      if (!list.length) continue;
      searchGroup(g);
      if (g === '应用') {
        for (const app of list) addSearchItem({ title: app.name, app, q, fn: () => launchApp(app) });
      } else if (g === '页面') {
        for (const { p, i } of list) addSearchItem({ title: p.name, ico: 'layers', q, fn: () => switchPage(i) });
      } else {
        for (const a of list) addSearchItem({ ...a, q });
      }
    }
    setSearchActive(0, false); // 默认高亮首项，Enter 直达
  }
  function openSearch(initial = '') {
    closeMenu();
    closeDrawer(); settings.close(); controlCenter.close({ immediate: true });
    markOpener();
    searchQuery = initial;
    $('#search-input').value = initial;
    $('#search-pop').hidden = false;
    renderSearch();
    openPanelFocus('#search-pop', '#search-input', true);
  }
  function closeSearch() {
    if ($('#search-pop').hidden) return;
    const input = $('#search-input');
    $('#search-pop').hidden = true;
    closePanelFocus();
    searchQuery = '';   // 下次打开回到快捷入口
    searchIdx = -1;
    input.value = '';
  }
  // 结果已收敛为单行小组，直接同步重绘，避免防抖窗口内按 Enter 命中旧结果
  $('#search-input').addEventListener('input', (e) => {
    searchQuery = e.target.value;
    renderSearch();
  });
  $('#search-close').addEventListener('click', closeSearch);
  $('#search-pop').addEventListener('click', (e) => { if (e.target.id === 'search-pop') closeSearch(); });

  return { open: openSearch, close: closeSearch, handleKey: handleSearchKey };
}
