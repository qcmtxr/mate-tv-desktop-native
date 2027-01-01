// 渲染层错误上报：未捕获异常 / 未处理的 Promise 拒绝 -> 宿主日志（[js:error] [renderer] ...）。
// 必须是 classic script 且位于 app.js 之前（CSP 禁内联脚本，故独立文件）：模块顶层求值抛异常时监听器得已挂好。
// 没有这一行，渲染层崩溃在外部只能看到"页面没起来"（2026-01-01 排查一次顶层 ReferenceError 时靠临时探针才定位）。
(function () {
  const fileOf = (url) => String(url || '').split('/').pop();
  // Chromium 的 Error 没有 fileName / lineNumber；位置只在 stack 里，取第一帧的 "文件名:行号"
  const fromStack = (r) => {
    const m = r && typeof r.stack === 'string' ? /([\w.\-]+\.(?:js|mjs)):(\d+):(\d+)/.exec(r.stack) : null;
    return m ? m[1] + ':' + m[2] : '?';
  };
  const send = (kind, msg, where) => {
    try {
      const d = window.desktop;
      if (!d || typeof d.rendererLog !== 'function') return;
      const p = d.rendererLog(kind + ' ' + String(msg).slice(0, 240) + ' @ ' + where);
      // 上报通道自身绝不能再产生 unhandledrejection（否则会自我触发成环）
      if (p && typeof p.catch === 'function') p.catch(() => {});
    } catch (_) {}
  };
  window.addEventListener('error', (e) => {
    if (!e || !e.message) return;  // 资源加载失败也会派发 error 事件（无 message），不记
    send('error', e.message, fileOf(e.filename) + ':' + (e.lineno || 0));
  });
  window.addEventListener('unhandledrejection', (e) => {
    const r = e && e.reason;
    send('rejection', (r && r.message) || String(r), fromStack(r));
  });
})();
