// 控制中心（音量 / 亮度 / 系统快捷入口）
// 通过依赖注入访问主模块状态与动作；data.js / focus.js 是叶子模块，直接 import。
// 2026-01-01 从 app.js 搬出（原 L1916-2003）：函数体逐字节保持，仅整体缩进 2 格。
import { launch } from './data.js';
import { markOpener, openPanelFocus, closePanelFocus } from './focus.js';

export function createControlCenter(deps) {
  const { $, settings } = deps;
  // ---------- 控制中心 ----------
  // 轨道已播放部分用 --p 表示，纯 CSS 渐变绘制，拖动时无需额外元素
  function paintRange(el) { if (el) el.style.setProperty('--p', `${el.value}%`); }
  function applyQuick(s) {
    $('#cc-wifi-sub').textContent = s.net.connected ? (s.net.ssid || '已连接') : (s.net.unknown ? '打开网络设置' : '未连接');
    $('#cc-wifi').classList.toggle('off', s.net.connected === false && !s.net.unknown);
    $('#cc-bt-sub').textContent = s.bt ? '已开启' : '关闭';
    $('#cc-bt').classList.toggle('off', !s.bt);
    if (s.volume != null && document.activeElement !== $('#cc-volume')) { $('#cc-volume').value = s.volume; $('#cc-vol-val').textContent = s.volume + '%'; }
    paintRange($('#cc-volume'));
    const briRow = $('#cc-brightness').closest('.cc-slider');
    if (s.brightness == null) briRow.style.display = 'none';
    else { briRow.style.display = ''; if (document.activeElement !== $('#cc-brightness')) $('#cc-brightness').value = s.brightness; }
    paintRange($('#cc-brightness'));
  }
  async function refreshQuick() {
    applyQuick(await window.desktop.getQuickState());
  }
  let ccCloseSeq = 0;  // 单调序号：旧退场 onfinish/兜底定时器不得隐藏重开后的面板
  let ccCloseAnim = null; // 在途 WAAPI 退场句柄，重开/立即关闭时取消
  function openControl() {
    markOpener();
    const p = $('#control-pop');
    ccCloseSeq++;
    if (ccCloseAnim) { ccCloseAnim.cancel(); ccCloseAnim = null; }
    p.classList.remove('is-closing'); // 解除 animation:none 后 pop-top 入场自动重播
    p.hidden = false;
    refreshQuick();
    openPanelFocus('#control-pop', '#cc-wifi');
  }
  function closeControl(opts) {
    const p = $('#control-pop');
    if (p.hidden) return;
    const immediate = !!(opts && opts.immediate === true);
    const reduce = !!(window.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches);
    if (p.classList.contains('is-closing')) {
      if (!immediate) return; // 退场中重复的用户关闭手势忽略；仅互斥切换可立即收尾
      ccCloseSeq++;
      if (ccCloseAnim) { ccCloseAnim.cancel(); ccCloseAnim = null; }
      p.classList.remove('is-closing');
      p.hidden = true;
      closePanelFocus();
      return;
    }
    const seq = ++ccCloseSeq;
    closePanelFocus(); // 退场开始即移走焦点，避免焦点留在消失中的面板
    if (immediate || reduce || typeof p.animate !== 'function') { p.hidden = true; return; }
    p.classList.add('is-closing'); // 屏蔽 CSS 入场动画覆盖 WAAPI，并禁止退场期点击穿透
    const ease = (getComputedStyle(document.documentElement).getPropertyValue('--ease-out') || 'cubic-bezier(.2,.8,.25,1)').trim();
    const anim = p.animate(
      [{ transform: 'none' }, { transform: 'translateY(-10px) scale(.97)' }],
      { duration: 160, easing: ease, fill: 'none' });
    ccCloseAnim = anim;
    let done = false;
    const finish = () => {
      if (done || seq !== ccCloseSeq) return; // 序号过期说明已重开，绝不能再设 hidden
      done = true;
      p.classList.remove('is-closing');
      p.hidden = true;
      ccCloseAnim = null;
    };
    anim.onfinish = finish;
    setTimeout(finish, 260); // 合成器被节流时的兜底，避免面板卡在 is-closing
  }
  $('#btn-control').addEventListener('click', () => {
    const p = $('#control-pop');
    (p.hidden || p.classList.contains('is-closing')) ? openControl() : closeControl();
  });
  $('#control-close').addEventListener('click', () => closeControl());
  $('#cc-wifi').addEventListener('click', () => launch('ms-settings:network-wifi', '网络'));
  $('#cc-bt').addEventListener('click', () => launch('ms-settings:bluetooth', '蓝牙'));
  $('#cc-eye').addEventListener('click', () => launch('ms-settings:nightlight', '夜间光'));
  $('#cc-dark').addEventListener('click', () => launch('ms-settings:colors', '主题'));
  // range 的 input 每帧都会触发；系统调用放到 change（松开）执行，
  // 避免拖拽时高频触发系统调用造成卡顿
  $('#cc-volume').addEventListener('input', (e) => { $('#cc-vol-val').textContent = e.target.value + '%'; paintRange(e.target); });
  $('#cc-volume').addEventListener('change', (e) => window.desktop.setVolume(+e.target.value));
  $('#cc-brightness').addEventListener('input', (e) => paintRange(e.target));
  $('#cc-brightness').addEventListener('change', (e) => window.desktop.setBrightness(+e.target.value));
  paintRange($('#cc-volume'));
  paintRange($('#cc-brightness'));
  $('#cc-app-settings').addEventListener('click', () => { closeControl({ immediate: true }); settings.open(); });
  $('#cc-win-settings').addEventListener('click', () => launch('ms-settings:', 'Windows 设置'));

  window.desktop.onOpenSettings(() => settings.open());
  document.addEventListener('pointerdown', (e) => {
    if (!e.target.closest('#control-pop, #btn-control')) closeControl();
  });

  return { applyQuick, open: openControl, close: closeControl };
}
