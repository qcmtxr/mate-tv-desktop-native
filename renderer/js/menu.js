// TV 交互内核 · 菜单子系统：右键/长按菜单、子菜单、键盘导航、TV 确认框、编辑菜单、重命名面板
// 通过依赖注入访问主模块状态与动作，避免与 app.js 全局状态耦合。
// 不注册任何全局事件监听——事件委托（contextmenu/pointer/click/键盘）按原顺序留在 app.js 黏合层，
// 本模块只提供机制，保证拆分后监听注册时序与拆分前逐字节一致。
// 2026-01-01 从 app.js 搬出（原 L43-341 / L556-595 / L676-692）：函数体逐字节保持，仅整体缩进 2 格；
// 唯二例外：showMenu 的 controlCenter.close 与 closeMenuOnlyOthers 的 searchMod.close 改经 panels 注入
// （二者是 app.js 后段才创建的 const，工厂期直接解构会 TDZ；panels 的 getter 在调用期才求值）。
export function createMenu(deps) {
  const { $, icon, stageScale, closeDrawer, showBlankMenu, panels } = deps;
  const SUBMENU_OPEN_MS = 80, SUBMENU_CLOSE_MS = 140;
  let menuEl = null, menuIdx = -1;
  let menuOpener = null;    // 菜单弹出前的焦点，关闭后归还给遥控器
  let menuOpenerHint;       // 右键入口显式指定的焦点归还目标（undefined = 未指定；null = 不归还）
  let submenuEl = null, submenuOpener = null, submenuTimer = 0, submenuSeq = 0;
  let lastPointerType = 'mouse'; // 供子菜单区分鼠标点击（保留原动作）与触屏/键盘点按（展开子项）
  let clickGuard = null;    // 长按后抑制误触 click

  const PANEL_SEL = '#ctx-menu, #ctx-submenu, #mini-prompt, #drawer, #settings, #control-pop, #search-pop, #organize-bar, #toast';
  function isBlankTarget(t) {
    if (!(t instanceof Element)) return false;
    if (t.closest(PANEL_SEL)) return false;
    return !t.closest('button, input, select, textarea, label, a, [data-tv-menu], [data-home], .ext-cell, .dock-item');
  }
  function menuEvent(el) {
    const r = el.getBoundingClientRect();
    return {
      clientX: Math.round(r.left + r.width / 2), clientY: Math.round(r.bottom - 6),
      target: el, preventDefault() {}, stopPropagation() {}, synthetic: true,
    };
  }
  function guardClick(el) { clickGuard = { el, until: performance.now() + 700 }; }
  // 长按/横滑后的 click 抑制：命中则由调用方 preventDefault + stopPropagation（guard 一次性消费）
  function blockedByClickGuard(e) {
    if (!clickGuard) return false;
    // 可能落在按下节点的公共祖先上（浏览器按最近共同祖先派发），
    // 所以除了「同元素 / 后代」还要拦「祖先」，否则会误启动应用
    const blocked = performance.now() < clickGuard.until &&
      (e.target === clickGuard.el || clickGuard.el?.contains(e.target) || e.target?.contains?.(clickGuard.el));
    clickGuard = null;
    return blocked;
  }
  function activateTv(el) {
    const t = el.classList?.contains('ext-cell') ? (el.querySelector('.ext-app') || el) : el;
    t.click?.();
  }

  function clearSubmenuTimer() { clearTimeout(submenuTimer); submenuTimer = 0; }
  function scheduleCloseSubmenu(delay = SUBMENU_CLOSE_MS) {
    clearSubmenuTimer();
    submenuTimer = setTimeout(() => closeSubmenu(false), delay);
  }
  function closeSubmenu(restoreFocus = false) {
    clearSubmenuTimer();
    submenuSeq++; // 使仍在等待异步子项的打开流程失效
    const opener = submenuOpener;
    if (opener && opener.isConnected) {
      opener.setAttribute('aria-expanded', 'false');
      opener.removeAttribute('aria-controls');
    }
    if (submenuEl) { submenuEl.remove(); submenuEl = null; }
    submenuOpener = null;
    if (restoreFocus && opener && opener.isConnected) {
      try { opener.focus({ preventScroll: true }); } catch { /* 忽略 */ }
    }
  }
  function closeMenu(restore = true) {
    closeSubmenu(false);
    if (menuEl) { menuEl.remove(); menuEl = null; }
    menuIdx = -1;
    // 焦点归还：遥控器关闭菜单后仍停在此前的图标上；鼠标点击别处关闭时不抢焦点
    if (restore && menuOpener && menuOpener.isConnected && menuOpener !== document.body) {
      try { menuOpener.focus({ preventScroll: true }); } catch { /* 忽略 */ }
    }
    menuOpener = null;
  }
  function menuItems() {
    return menuEl ? [...menuEl.querySelectorAll('.menu-item:not(:disabled)')] : [];
  }
  // 子菜单定位：与父菜单同处 #ui 缩放舞台，坐标按舞台缩放换算；右侧空间不足时向左翻转。
  function positionSubmenu(trigger) {
    if (!submenuEl || !menuEl) return;
    const s = stageScale();
    const vw = innerWidth / s, vh = innerHeight / s;
    const r = trigger.getBoundingClientRect();
    const tr = { left: r.left / s, right: r.right / s, top: r.top / s };
    submenuEl.style.maxHeight = Math.min(Math.round(vh * 0.7), 560) + 'px';
    const w = submenuEl.getBoundingClientRect().width / s;
    const h = Math.min(submenuEl.scrollHeight / s, Math.round(vh * 0.7), 560);
    const flip = tr.right + w > vw - 8;
    let left = flip ? tr.left - w + 2 : tr.right - 2; // 与父项微重叠 2px，形成连续热区防闪烁
    left = Math.min(Math.max(8, left), Math.max(8, vw - w - 8));
    const top = Math.min(Math.max(8, tr.top - 8), Math.max(8, vh - h - 8));
    submenuEl.style.left = left + 'px';
    submenuEl.style.top = top + 'px';
    submenuEl.style.transformOrigin = flip ? 'right center' : 'left center';
    submenuEl.classList.toggle('flip-left', flip);
  }
  // 渲染子菜单项：与父菜单共用 .menu-item 样式与点击/焦点语义，无递归子菜单（保持一层，避免多层遮挡）
  function buildSubmenu(trigger, children, label) {
    const m = document.createElement('div');
    m.id = 'ctx-submenu';
    m.className = 'menu-sub';
    m.setAttribute('role', 'menu');
    m.setAttribute('aria-label', label || '子菜单');
    m.addEventListener('pointerenter', clearSubmenuTimer);
    m.addEventListener('pointerleave', () => scheduleCloseSubmenu());
    for (const it of children) {
      if (it.sep) { const s = document.createElement('div'); s.className = 'menu-sep'; m.appendChild(s); continue; }
      const b = document.createElement('button');
      b.className = 'menu-item' + (it.danger ? ' danger' : '');
      b.setAttribute('role', 'menuitem');
      b.disabled = !!it.disabled;
      b.innerHTML = `<span class="menu-ico">${it.svg || icon(it.ico || 'more')}</span><span class="menu-label"></span>`;
      b.querySelector('.menu-label').textContent = it.label;
      b.addEventListener('click', (e) => { e.stopPropagation(); closeMenu(); it.fn && it.fn(); });
      b.addEventListener('pointerenter', () => { try { b.focus({ preventScroll: true }); } catch { /* 忽略 */ } });
      m.appendChild(b);
    }
    return m;
  }
  async function openSubmenu(trigger, focusFirst = false) {
    const it = trigger.__menuItem;
    if (!it || !menuEl || !it.children) return;
    clearSubmenuTimer();
    if (submenuOpener === trigger && submenuEl) {
      if (focusFirst) submenuEl.querySelector('.menu-item:not(:disabled)')?.focus({ preventScroll: true });
      return;
    }
    const token = ++submenuSeq;
    let children = typeof it.children === 'function' ? it.children() : it.children;
    if (children && typeof children.then === 'function') children = await children;
    if (token !== submenuSeq || !menuEl || !trigger.isConnected) return;
    if (!children || !children.length) return;
    closeSubmenu(false);
    submenuOpener = trigger;
    trigger.setAttribute('aria-expanded', 'true');
    trigger.setAttribute('aria-controls', 'ctx-submenu');
    const m = buildSubmenu(trigger, children, it.label);
    ($('#ui') || document.body).appendChild(m);
    submenuEl = m;
    positionSubmenu(trigger);
    if (focusFirst) m.querySelector('.menu-item:not(:disabled)')?.focus({ preventScroll: true });
  }
  function showMenu(x, y, items, opts = {}) {
    closeMenu(false); // 切换/重开菜单时不把焦点闪回旧打开者
    if (!opts.keepPanels) { panels.controlCenter.close({ immediate: true }); closeMenuOnlyOthers(); }
    const active = document.activeElement;
    menuOpener = opts.opener !== undefined ? opts.opener
      : menuOpenerHint !== undefined ? menuOpenerHint
      : (active && active !== document.body ? active : null);
    const m = document.createElement('div');
    m.id = 'ctx-menu';
    m.setAttribute('role', 'menu');
    m.addEventListener('pointerleave', () => scheduleCloseSubmenu(60));
    if (opts.title) {
      const h = document.createElement('div');
      h.className = 'menu-head';
      const t = document.createElement('div');
      t.className = 'menu-title'; t.textContent = opts.title;
      h.appendChild(t);
      if (opts.desc) { const d = document.createElement('div'); d.className = 'menu-desc'; d.textContent = opts.desc; h.appendChild(d); }
      m.appendChild(h);
    }
    for (const it of items) {
      if (it.sep) { const s = document.createElement('div'); s.className = 'menu-sep'; m.appendChild(s); continue; }
      const b = document.createElement('button');
      b.className = 'menu-item' + (it.danger ? ' danger' : '');
      b.setAttribute('role', 'menuitem');
      b.disabled = !!it.disabled;
      const hasChildren = !it.disabled && !!it.children;
      b.__menuItem = it;
      if (hasChildren) { b.setAttribute('aria-haspopup', 'menu'); b.setAttribute('aria-expanded', 'false'); }
      b.innerHTML = `<span class="menu-ico">${it.svg || icon(it.ico || 'more')}</span><span class="menu-label"></span>` +
        (hasChildren ? `<span class="menu-arrow" aria-hidden="true">${icon('arrow_right')}</span>` : '');
      b.querySelector('.menu-label').textContent = it.label;
      b.addEventListener('click', (e) => {
        e.stopPropagation();
        // 鼠标点击保留原入口动作；键盘 Enter/Space 与触屏点按展开子项（触屏无悬停态）
        if (hasChildren && (e.detail === 0 || lastPointerType !== 'mouse')) {
          clearSubmenuTimer();
          if (submenuOpener === b && submenuEl) closeSubmenu(true);
          else openSubmenu(b, e.detail === 0);
          return;
        }
        closeMenu();
        it.fn && it.fn();
      });
      if (!it.disabled) {
        b.addEventListener('pointerenter', (e) => {
          const enabled = menuItems();
          const i = enabled.indexOf(b);
          if (i < 0) return;
          menuIdx = i;
          // 悬停与键盘索引同步：仅悬停后按 Enter 也命中当前高亮项
          if (!opts.keepFocus) { try { b.focus({ preventScroll: true }); } catch { /* 忽略 */ } }
          if (hasChildren) {
            clearSubmenuTimer();
            if (e.pointerType !== 'touch' && e.pointerType !== 'pen') submenuTimer = setTimeout(() => openSubmenu(b), SUBMENU_OPEN_MS);
          } else if (submenuOpener) scheduleCloseSubmenu(60);
        });
        if (hasChildren) b.addEventListener('pointerleave', () => scheduleCloseSubmenu());
      }
      m.appendChild(b);
    }
    // 菜单挂在缩放舞台 #ui 内：字号/圆角/最大高度随舞台缩放，高分屏不再缩成半尺寸
    const s = stageScale();
    const vw = innerWidth / s, vh = innerHeight / s;
    m.style.maxHeight = Math.min(Math.round(vh * 0.7), 560) + 'px';
    ($('#ui') || document.body).appendChild(m);
    const r = m.getBoundingClientRect();
    const w = r.width / s, h = r.height / s;
    const sx = x / s, sy = y / s;
    const left = Math.min(Math.max(8, sx), Math.max(8, vw - w - 8));
    const top = Math.min(Math.max(8, sy), Math.max(8, vh - h - 8));
    m.style.left = left + 'px';
    m.style.top = top + 'px';
    // 弹出动画从点击点展开：水平对准光标，贴底翻转时原点改到底部
    m.style.transformOrigin = `${Math.min(Math.max(12, sx - left), Math.max(12, w - 12))}px ${top < sy ? 'bottom' : 'top'}`;
    menuEl = m;
    const enabled = menuItems();
    menuIdx = opts.safe ? Math.max(0, enabled.length - 1) : 0;
    // 编辑菜单 keepFocus：不抢输入框焦点，光标与选区保持可见
    if (!opts.keepFocus) enabled[menuIdx]?.focus({ preventScroll: true }); // 遥控器焦点默认落在首项（危险确认默认取消）
  }
  // 原生 confirm 的 TV 风格替代：列表式确认菜单（方向键上下 + 确认键 / Esc 返回）
  function showConfirm(x, y, { title = '请确认', desc = '', ok = '确定', danger = false, fn }) {
    showMenu(x, y, [
      { label: ok, ico: danger ? 'delete' : 'allread', danger, fn },
      { label: '取消', ico: 'close', fn: () => {} },
    ], { title, desc, safe: true });
  }
  function closeMenuOnlyOthers() {
    if (!$('#search-pop').hidden) panels.searchMod.close();
    if (!$('#drawer').hidden) closeDrawer();
  }
  function handleMenuKey(e) {
    if (!menuEl) return false;
    // 子菜单已展开且焦点在其中：方向键在子项内循环，Esc/← 收起并把焦点还给父项
    if (submenuEl && submenuEl.contains(document.activeElement)) {
      const subs = [...submenuEl.querySelectorAll('.menu-item:not(:disabled)')];
      if (!subs.length) return false;
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        e.preventDefault(); e.stopPropagation();
        const i = subs.indexOf(document.activeElement);
        const n = subs.length;
        subs[((i + (e.key === 'ArrowDown' ? 1 : -1)) % n + n) % n].focus(); return true;
      }
      if (e.key === 'Enter' || e.key === ' ') {
        e.preventDefault(); e.stopPropagation();
        subs[Math.max(0, subs.indexOf(document.activeElement))]?.click(); return true;
      }
      if (e.key === 'Escape' || e.key === 'ArrowLeft') {
        e.preventDefault(); e.stopPropagation();
        closeSubmenu(true); return true;
      }
      return false;
    }
    const items = menuItems();
    if (!items.length) return false;
    const focused = items.indexOf(document.activeElement);
    if (focused >= 0) menuIdx = focused;
    const cur = items[Math.max(0, menuIdx)];
    if (e.key === 'ArrowRight' && cur?.__menuItem?.children) {
      e.preventDefault(); e.stopPropagation();
      openSubmenu(cur, true); return true;
    }
    if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
      e.preventDefault(); e.stopPropagation();
      const n = items.length;
      menuIdx = ((menuIdx + (e.key === 'ArrowDown' ? 1 : -1)) % n + n) % n;
      if (submenuOpener && submenuOpener !== items[menuIdx]) closeSubmenu(false);
      items[menuIdx].focus(); return true;
    }
    if (e.key === 'Enter' || e.key === ' ') {
      if (cur?.__menuItem?.children) {
        e.preventDefault(); e.stopPropagation();
        if (submenuOpener === cur && submenuEl) closeSubmenu(true);
        else openSubmenu(cur, true);
        return true;
      }
      e.preventDefault(); e.stopPropagation();
      cur?.click(); return true;
    }
    if (e.key === 'Escape' || e.key === 'ArrowLeft') {
      e.preventDefault(); e.stopPropagation();
      if (submenuEl) closeSubmenu(true); else closeMenu(); return true;
    }
    return false;
  }

  // 长按绑定改为全局委托：DOM 重建后无需重新挂监听，右键/键盘共用同一入口
  function bindLongPress(el, handler) {
    if (!el) return;
    el.dataset.tvMenu = '1';
    el.__tvMenu = handler;
  }
  function fireMenu(el, e) {
    if (el?.__tvMenu) el.__tvMenu(e || menuEvent(el));
    else showBlankMenu(e?.clientX ?? innerWidth / 2, e?.clientY ?? innerHeight / 2);
  }

  // 右键 = 菜单键：图标出自身菜单，空白出桌面菜单，输入框出编辑菜单；全局屏蔽 Chromium 原生菜单
  const EDIT_ICONS = {
    cut: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><circle cx="6.5" cy="17.5" r="2.7"/><circle cx="17.5" cy="17.5" r="2.7"/><path d="M8.4 15.6L18 4M15.6 15.6L6 4"/></svg>',
    copy: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round"><rect x="8.5" y="8.5" width="11" height="11" rx="2"/><path d="M15.5 5.5v-.2a1.8 1.8 0 0 0-1.8-1.8H6A2 2 0 0 0 4 5.5v7.7a1.8 1.8 0 0 0 1.8 1.8h.2"/></svg>',
    paste: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round"><rect x="5" y="5" width="14" height="16" rx="2"/><path d="M9 5V4a1 1 0 0 1 1-1h4a1 1 0 0 1 1 1v1M9 11h6M9 15h4"/></svg>',
    selectAll: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8"><rect x="3.5" y="3.5" width="17" height="17" rx="3" stroke-dasharray="3.2 2.6"/><rect x="8" y="8" width="8" height="8" rx="1.6" fill="currentColor" stroke="none"/></svg>',
  };
  function isTextEditable(el) {
    if (!el || el.tagName === 'SELECT' || el.tagName === 'BUTTON') return false;
    if (el.isContentEditable) return true;
    if (el.tagName === 'TEXTAREA') return true;
    if (el.tagName !== 'INPUT') return false;
    return ['text', 'search', 'email', 'url', 'tel', 'password', 'number'].includes((el.type || 'text').toLowerCase());
  }
  function showEditMenu(x, y, field) {
    const writable = !field.disabled && !field.readOnly && !field.hasAttribute('readonly');
    let hasSel = false, hasContent = false;
    if (field.tagName === 'INPUT' || field.tagName === 'TEXTAREA') {
      try {
        hasSel = field.selectionEnd > field.selectionStart;
        hasContent = (field.value || '').length > 0;
      } catch { /* 部分 input 类型不支持 selection API */ }
    } else {
      hasSel = !!String(getSelection() || '').length;
      hasContent = (field.textContent || '').length > 0;
    }
    const act = (cmd) => () => {
      try { field.focus({ preventScroll: true }); } catch { /* 忽略 */ }
      window.desktop.editAction(cmd);
    };
    showMenu(x, y, [
      { label: '剪切', svg: EDIT_ICONS.cut, disabled: !writable || !hasSel, fn: act('cut') },
      { label: '复制', svg: EDIT_ICONS.copy, disabled: !hasSel, fn: act('copy') },
      { label: '粘贴', svg: EDIT_ICONS.paste, disabled: !writable, fn: act('paste') },
      { sep: true },
      { label: '全选', svg: EDIT_ICONS.selectAll, disabled: !hasContent, fn: act('selectAll') },
    ], { keepFocus: true, keepPanels: true, opener: field });
  }

  // 重命名小面板（TV 列表菜单里的「重命名」入口）
  function showPrompt(x, y, value, cb) {
    closeMenu();
    const p = $('#mini-prompt');
    const input = $('#mini-input');
    input.value = value || '';
    p.hidden = false;
    // 面板位于 zoom 舞台内：client 坐标需除以舞台缩放，否则非 100% 缩放下位置会二次偏移
    const s = stageScale();
    const r = p.getBoundingClientRect();
    const w = r.width / s, h = r.height / s;
    p.style.left = Math.min(Math.max(8, x / s), innerWidth / s - w - 8) + 'px';
    p.style.top = Math.min(Math.max(8, y / s - h - 8), innerHeight / s - h - 8) + 'px';
    input.focus(); input.select();
    const done = (ok) => { p.hidden = true; $('#mini-ok').onclick = null; input.onkeydown = null; if (ok) cb(input.value.trim()); };
    $('#mini-ok').onclick = () => done(true);
    input.onkeydown = (e) => { if (e.key === 'Enter') done(true); if (e.key === 'Escape') done(false); };
  }

  return {
    PANEL_SEL, showMenu, showConfirm, showPrompt, showEditMenu, isTextEditable, closeMenu,
    handleMenuKey, bindLongPress, fireMenu, menuEvent, guardClick, activateTv, isBlankTarget,
    blockedByClickGuard, setLastPointerType: (t) => { lastPointerType = t; }, setMenuOpenerHint: (v) => { menuOpenerHint = v; },
    isMenuOpen: () => !!menuEl,
  };
}
