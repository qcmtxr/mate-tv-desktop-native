// 启动探针：HTML 解析最早期就执行（classic script，位于 head 首行），
// 用于区分"资源/解析阻塞"与"脚本自身执行慢"。只读 performance 时间戳，不改任何行为。
(function () {
  const t = () => Math.round(performance.now());
  const marks = {};
  const mark = (k) => { if (!(k in marks)) marks[k] = t(); };
  mark('probe');
  document.addEventListener('DOMContentLoaded', () => mark('dom'));
  addEventListener('load', () => mark('load'));

  // 首屏关键资源的完成时刻（responseEnd），按结束时间排序，只保留前 24 条避免日志过长
  function resources() {
    try {
      return performance.getEntriesByType('resource')
        .map((r) => ({ name: String(r.name).split('/').pop(), end: Math.round(r.responseEnd), dur: Math.round(r.duration) }))
        .sort((a, b) => a.end - b.end)
        .slice(0, 24);
    } catch (_) { return []; }
  }

  window.__bootProbe = { marks, resources };
})();