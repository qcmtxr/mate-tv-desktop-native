// TV 交互内核 · 整理模式 + 拖拽引擎：整理态进出、iOS 式拖拽排序（浮起 ghost + 占位让位 + 跨区移动 + 满区换位）
// 通过依赖注入访问主模块状态与动作，避免与 app.js 全局状态耦合。
// 不注册任何全局事件监听——按压/指针/click/dragstart 委托按原顺序留在 app.js 黏合层，
// 本模块只提供机制；可排序分区的顺序读写契约（SORT_ZONES）留在 app.js（其 set 侧写主模块的 let 状态），
// 以 zones 注入。2026-01-01 从 app.js 搬出（原 L343-362 / L438-549）：函数体逐字节保持，仅整体缩进 2 格；
// 唯二例外：enterOrganize 的切页手势丢弃改为 discardSwipe() 回调（drag 是主模块 let，跨模块不可直接赋值）、
// finishDrag 的 SORT_ZONES 改读 zones。
export function createOrganize(deps) {
  const { $, toast, closeMenu, guardClick, rebuildDesktop, stageScale, zones, zoneTitle, discardSwipe } = deps;
  let organizing = false;   // 整理模式（TV 编辑页面）
  let dragSess = null;      // 拖拽会话
  let lastDragTs = 0;       // 拖拽结束后短暂屏蔽切页手势

  function enterOrganize(quiet = false) {
    if (organizing) return;
    discardSwipe(); // 进入整理态时丢弃进行中的切页手势：否则松手后还会翻页，场景也可能停在半路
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
    closeMenu();
    if (!quiet) toast('桌面布局已保存');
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
    guardClick(el);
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
    const def = zones[zoneId];
    if (!def || def.readonly) {

      rebuildDesktop(); return;
    }
    const order = [...(zoneEl?.querySelectorAll(':scope > [data-path]') || [])].map(x => x.dataset.path);
    const desired = [...new Set(order)];
    const src = d.srcZone && d.srcZone !== zoneId ? zones[d.srcZone] : null;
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

  return {
    enterOrganize, exitOrganize,
    isOrganizing: () => organizing, isDragging: () => !!dragSess,
    startDrag, moveDrag, finishDrag,
    msSinceDrag: () => performance.now() - lastDragTs,
  };
}
