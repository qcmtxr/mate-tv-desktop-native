// 卡片物理受光：按指针到卡片的最近距离衰减，给周围玻璃卡写入同源柔光变量。
// - 复用 cursor-glow 的指针事件回调，只在一帧内合并更新（最多 1 次 rAF/帧，停手即停）
// - 光晕关闭 / 指针离开 / 失焦时清空变量并移除 has-light，不保留常驻循环
const SELECTOR = '#home-row > .home-wide, #home-row > .home-square';
const RADIUS = 220;    // 光照影响半径（px）
const MAX_A = 0.045;   // 整卡均匀受光不透明度（只提亮整卡，不做偏心光斑）

export function createCardLight() {
  const row = document.querySelector('#home-row');
  let enabled = true;
  let px = 0, py = 0, hasPoint = false;
  let cards = [];
  let dirty = true;
  let raf = 0;

  const resetCard = (c) => {
    if (!c.active) return;
    c.active = false;
    c.el.classList.remove('has-light');
    c.el.style.removeProperty('--light-x');
    c.el.style.removeProperty('--light-y');
    c.el.style.removeProperty('--light-a');
    c.el.style.removeProperty('--light-rim');
  };
  const refresh = () => {
    for (const c of cards) resetCard(c);
    cards = [...document.querySelectorAll(SELECTOR)].map((el) => ({ el, rect: null, active: false }));
    dirty = true;
  };
  const measure = () => {
    for (const c of cards) c.rect = c.el.getBoundingClientRect();
    dirty = false;
  };
  const clearAll = () => {
    if (raf) { cancelAnimationFrame(raf); raf = 0; }
    hasPoint = false;
    if (!cards.length) refresh();
    for (const c of cards) resetCard(c);
  };
  const flush = () => {
    raf = 0;
    if (!enabled || !hasPoint) return;
    if (dirty) measure();
    for (const c of cards) {
      const r = c.rect;
      if (!r || r.width <= 0 || r.height <= 0) { resetCard(c); continue; }
      const dx = px < r.left ? r.left - px : px > r.right ? px - r.right : 0;
      const dy = py < r.top ? r.top - py : py > r.bottom ? py - r.bottom : 0;
      const t = Math.max(0, 1 - Math.hypot(dx, dy) / RADIUS);
      const k = t * t;
      if (k < 0.004) { resetCard(c); continue; }
      c.el.classList.add('has-light');
      c.el.style.setProperty('--light-x', `${(px - r.left).toFixed(1)}px`);
      c.el.style.setProperty('--light-y', `${(py - r.top).toFixed(1)}px`);
      c.el.style.setProperty('--light-a', (k * MAX_A).toFixed(3));
      c.el.style.setProperty('--light-rim', (k * 0.34).toFixed(3));
      c.active = true;
    }
  };
  const schedule = () => { if (!raf) raf = requestAnimationFrame(flush); };

  refresh();
  if (row && typeof MutationObserver === 'function') {
    new MutationObserver(() => {
      refresh();
      if (hasPoint && enabled) schedule();
    }).observe(row, { childList: true });
  }
  window.addEventListener('resize', () => {
    dirty = true;
    if (hasPoint && enabled) schedule();
  }, { passive: true });

  return {
    point(x, y) {
      if (!enabled) return;
      px = x; py = y; hasPoint = true;
      schedule();
    },
    clear() { clearAll(); },
    setEnabled(on) {
      on = !!on;
      if (on === enabled) return;
      enabled = on;
      if (!enabled) clearAll();
    },
  };
}
