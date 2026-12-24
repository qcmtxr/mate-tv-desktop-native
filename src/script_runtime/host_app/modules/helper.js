'use strict';
// 宿主端原生助手适配层。
//
// 原生助手进程（matetv-helper.exe）由 Host 层托管：
//   MediaManager  —— SMTC 媒体会话通道（状态/进度/播放控制）
//   SystemManager —— 系统查询通道（net / bt / vol / bri）
// 这里只做接口适配，保持与旧 Node 版 helper.js 完全一致的接口形态，
// 使 media.js / system.js 的业务逻辑无需任何改动。

function createHelper({ appRoot }) {
  const available = !!globalThis.__native.mediaAvailable();
  const mediaHandlers = { state: [], progress: [], unsupported: [] };

  const emit = (kind, payload) => {
    for (const fn of mediaHandlers[kind]) {
      try { fn(payload); } catch (e) { console.error('[helper] handler failed:', e.message); }
    }
  };

  // Bridge 把原生助手的行协议事件推送到这里
  globalThis.__onHelperState = (json) => {
    let msg;
    try { msg = JSON.parse(json); } catch { return; }
    if (!msg || typeof msg !== 'object') return;
    if (msg.unsupported) emit('unsupported', msg);
    emit('state', msg);
  };
  globalThis.__onHelperProgress = (json) => {
    let msg;
    try { msg = JSON.parse(json); } catch { return; }
    if (!msg || typeof msg !== 'object') return;
    emit('progress', msg);
  };

  return {
    available,
    // 启动助手进程（幂等）
    start() { __native.mediaStart(); return available; },
    // 媒体控制命令：toggle / play / pause / next / prev
    command(cmd) { return __native.mediaCommand(cmd); },
    // 请求-响应：超时或助手不可用时 resolve(null)
    request(cmd, timeout = 8000) { return __native.helperRequest(cmd, timeout); },
    onState(fn) { mediaHandlers.state.push(fn); },
    onProgress(fn) { mediaHandlers.progress.push(fn); },
    onUnsupported(fn) { mediaHandlers.unsupported.push(fn); },
    kill() { __native.mediaStop(); },
  };
}

module.exports = { createHelper };
