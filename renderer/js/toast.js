// Toast（Vision 胶囊提示组件）
// 内层隐藏定时器与显示定时器一并保存/清理，避免旧提示的淡出回调隐藏新提示。
export function createToast(getEl) {
  let toastTimer = 0;
  let toastHideTimer = 0;
  return function toast(msg) {
    const t = getEl();
    if (!t) return;
    t.textContent = msg;
    t.hidden = false;
    requestAnimationFrame(() => t.classList.add('show'));
    clearTimeout(toastTimer);
    clearTimeout(toastHideTimer);
    toastTimer = setTimeout(() => {
      t.classList.remove('show');
      toastHideTimer = setTimeout(() => { t.hidden = true; }, 260);
    }, 1800);
  };
}
