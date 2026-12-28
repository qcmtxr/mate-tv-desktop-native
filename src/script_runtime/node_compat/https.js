'use strict';
// ScriptRuntime / NodeCompatibility —— 内置模块 "https"（Node 风格事件 API 的最小实现）。
// 真实请求由 C++ Bridge 的 WinHTTP 原语完成。
const N = globalThis.__native;
module.exports = {
  get(url, opts = {}, cb) {
    const hdr = opts.headers || {};
    const headerLines = Object.entries(hdr).map(([k, v]) => k + ': ' + v).join('\r\n');
    const timeoutMs = opts.timeout || 8000;
    const state = { done: false, handlers: {}, destroyed: false, timers: [] };
    const res = {
      statusCode: 0,
      headers: {},
      resume() {},
      on(ev, fn) { (state.handlers[ev] || (state.handlers[ev] = [])).push(fn); return this; },
      emit(ev, arg) { for (const f of (state.handlers[ev] || [])) f(arg); },
    };
    const req = {
      on(ev, fn) { (state[ev + 'Fns'] || (state[ev + 'Fns'] = [])).push(fn); return this; },
      destroy() { state.destroyed = true; state.timers.forEach(clearTimeout); },
    };
    const fail = (err) => {
      if (state.done || state.destroyed) return;
      state.done = true;
      state.timers.forEach(clearTimeout);
      (state.errorFns || []).forEach((f) => f(err || new Error('network')));
    };
    const timer = setTimeout(() => {
      (state.timeoutFns || []).forEach((f) => f());
      fail(new Error('timeout'));
    }, timeoutMs + 500);
    state.timers.push(timer);
    N.httpGet(String(url), headerLines, timeoutMs, 1024 * 1024, opts.proxy ? String(opts.proxy) : '').then((r) => {
      if (state.done || state.destroyed) return;
      clearTimeout(timer);
      const status = r.status || 0;
      res.statusCode = status;
      res.headers['retry-after'] = r.retryAfter ? String(r.retryAfter) : undefined;
      res.headers['Retry-After'] = res.headers['retry-after'];
      try { cb(res); } catch (e) { console.error('[https] cb error', e.message); }
      if (status !== 200) return;
      setTimeout(() => {
        if (state.done || state.destroyed) return;
        state.done = true;
        const raw = String(r.body || '');
        const bytes = Buffer.from(raw, 'utf8');
        const CH = 65536;
        for (let i = 0; i < bytes.length; i += CH) {
          if (state.destroyed) break; // 上游已因超限 destroy()，不再继续派发剩余分块
          res.emit('data', bytes.subarray(i, Math.min(bytes.length, i + CH)));
        }
        res.emit('end');
      }, 0);
    }).catch(fail);
    return req;
  },
};
