// 追光光标：深底暖白柔光核 / 浅底暖金柔光核（按指针处壁纸局部亮度自动切换）
// - 启动时不预先出现在屏幕中心，首次移动直接在指针处显示
// - 指针事件内直接写 translate3d，不做 rAF 插值/平滑，消除跟随延迟
// - 鼠标 / 触控 / 笔一视同仁：pointerrawupdate（Chromium 原始指针事件，不按帧合并）优先，
//   pointermove 兜住触摸/笔与合成事件，mousemove 兜底；触屏抬起（pointerup/cancel）隐藏
// - 离开窗口/失焦/关闭设置时隐藏（opacity 过渡），不保留任何常驻循环
export function createCursorGlow(el, hooks = {}) {
  if (!el) return { setEnabled() {} };
  let enabled = true;
  let inside = false;
  let visible = false;
  let lastX = 0, lastY = 0;
  let appliedX = NaN, appliedY = NaN;
  let lastTouchUp = 0;   // 触屏抬起后的兼容 mousemove 冷却（避免光晕重新亮在旧触点）

  const GW = 32, GH = 18;
  let grid = null, mediaRef = null, gridW = 0, gridH = 0, lastTry = 0, lastSample = 0, lightOn = false;
  const mediaNow = () => {
    const wp = document.getElementById('wallpaper');
    if (!wp) return null;
    for (let i = wp.children.length - 1; i >= 0; i--) {
      const n = wp.children[i];
      if (n.tagName === 'IMG' || n.tagName === 'VIDEO') return n;
    }
    return null;
  };
  const sample = (force = false) => {
    const now = performance.now();
    if (!force && now - lastTry < 300) return;
    lastTry = now;
    const media = mediaNow();
    if (!media) { grid = null; mediaRef = null; return; }
    const w = media.videoWidth || media.naturalWidth;
    const h = media.videoHeight || media.naturalHeight;
    if (!w || !h) {
      if (media !== mediaRef) {
        mediaRef = media; grid = null;
        media.addEventListener(media.tagName === 'VIDEO' ? 'loadeddata' : 'load', () => { mediaRef = null; sample(true); if (visible) applyTone(lastX, lastY); }, { once: true });
      }
      return;
    }
    if (media === mediaRef && grid && !force) return;
    try {
      const c = document.createElement('canvas'); c.width = GW; c.height = GH;
      const g = c.getContext('2d', { willReadFrequently: true });
      g.drawImage(media, 0, 0, GW, GH);
      const d = g.getImageData(0, 0, GW, GH).data;
      const arr = new Float32Array(GW * GH);
      for (let i = 0, j = 0; i < d.length; i += 4, j++) arr[j] = (0.2126 * d[i] + 0.7152 * d[i + 1] + 0.0722 * d[i + 2]) / 255;
      grid = arr; mediaRef = media; gridW = w; gridH = h; lastSample = performance.now();
    } catch (e) { grid = null; mediaRef = media; }
  };
  // 视频壁纸采样（drawImage + getImageData 同步读回）挪出指针事件热路径：
  // 过期时先沿用旧网格，等下一任务再刷新并补一次色调判定，避免移动中周期性卡顿
  let resampleTimer = 0;
  const scheduleResample = () => {
    if (resampleTimer) return;
    resampleTimer = setTimeout(() => {
      resampleTimer = 0;
      sample(true);
      if (visible) applyTone(lastX, lastY);
    }, 0);
  };
  const lumaAt = (mx, my) => {
    if (!grid) return -1;
    if (mediaRef && mediaRef.tagName === 'VIDEO' && performance.now() - lastSample > 2500) scheduleResample();
    if (!grid) return -1;
    const W = window.innerWidth || 1, H = window.innerHeight || 1;
    const sc = Math.max(W / gridW, H / gridH);
    const dw = gridW * sc, dh = gridH * sc;
    const u = Math.min(1, Math.max(0, (mx - (W - dw) / 2) / dw));
    const v = Math.min(1, Math.max(0, (my - (H - dh) / 2) / dh));
    const fx = u * (GW - 1), fy = v * (GH - 1);
    const x0 = Math.floor(fx), y0 = Math.floor(fy);
    const x1 = Math.min(GW - 1, x0 + 1), y1 = Math.min(GH - 1, y0 + 1);
    const tx = fx - x0, ty = fy - y0;
    const a = grid[y0 * GW + x0] * (1 - tx) + grid[y0 * GW + x1] * tx;
    const b = grid[y1 * GW + x0] * (1 - tx) + grid[y1 * GW + x1] * tx;
    return a * (1 - ty) + b * ty;
  };
  const setLight = (on) => {
    if (on === lightOn) return;
    lightOn = on;
    el.classList.toggle('is-on-light', on);
  };
  const applyTone = (mx, my) => {
    if (!grid) sample();
    const l = lumaAt(mx, my);
    if (l < 0) { setLight(false); return; }
    if (l > 0.66) setLight(true);
    else if (l < 0.56) setLight(false);
  };
  const onWallpaper = () => {
    grid = null; mediaRef = null; lastTry = 0; sample(true);
    if (visible) applyTone(lastX, lastY);
  };
  window.addEventListener('wallpaper-ready', onWallpaper);
  sample(true);

  const show = () => {
    if (visible) return;
    visible = true;
    el.classList.add('is-visible');
  };
  const hide = () => {
    if (!visible) return;
    visible = false;
    el.classList.remove('is-visible');
    if (hooks.onHide) hooks.onHide();
  };
  const apply = (mx, my) => {
    if (!enabled) return false;
    if (visible && mx === appliedX && my === appliedY) return false;
    appliedX = mx;
    appliedY = my;
    el.style.transform = `translate3d(${mx}px, ${my}px, 0)`;
    applyTone(mx, my);
    show();
    return true;
  };
  const onMove = (e) => {
    // 触屏抬起后的兼容 mousemove（无 pointerType）不重新点亮光晕
    if (e.type === 'mousemove' && e.pointerType === undefined && performance.now() - lastTouchUp < 400) return;
    inside = true;
    lastX = e.clientX;
    lastY = e.clientY;
    if (apply(lastX, lastY) && hooks.onMove) hooks.onMove(lastX, lastY);
  };
  const onPointerUp = (e) => {
    if (e.pointerType !== 'touch') return;
    lastTouchUp = performance.now();
    inside = false;
    hide();
  };

  window.addEventListener('mousemove', onMove, { passive: true });
  window.addEventListener('pointermove', onMove, { passive: true });
  if ('onpointerrawupdate' in window) {
    window.addEventListener('pointerrawupdate', onMove, { passive: true, capture: true });
  }
  window.addEventListener('pointerup', onPointerUp, { passive: true });
  window.addEventListener('pointercancel', onPointerUp, { passive: true });
  const onLeave = () => { inside = false; hide(); };
  document.documentElement.addEventListener('mouseleave', onLeave);
  window.addEventListener('blur', onLeave);

  return {
    setEnabled(on) {
      on = !!on;
      if (on === enabled) return;
      enabled = on;
      if (!enabled) { hide(); return; }
      if (inside && apply(lastX, lastY) && hooks.onMove) hooks.onMove(lastX, lastY);
    },
  };
}
