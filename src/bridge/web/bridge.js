(function () {
  'use strict';
  if (window.desktop) return;

  const pending = new Map();
  const listeners = new Map();
  // 周期推送型/一次性状态通道：页面订阅可能晚于宿主推送（尤其故障恢复后重新导航，
  // 或后台重扫在首屏脚本订阅前就完成），这里缓存最后一次值，订阅时立即回放。
  // apps-updated 必须回放：首屏加载期间宿主就可能完成重扫并推送，晚订阅的页面会永远漏掉。
  const REPLAY_CHANNELS = new Set(['media-state', 'media-progress', 'apps-updated']);
  const lastByChannel = new Map();
  let seq = 1;

  function deliver(channel, payload) {
    if (REPLAY_CHANNELS.has(channel)) lastByChannel.set(channel, payload);
    const list = listeners.get(channel);
    if (!list) return;
    for (const cb of [...list]) {
      try { cb(payload); } catch (e) { console.error('[bridge] listener error', channel, e); }
    }
  }

  function subscribe(channel, cb) {
    if (typeof cb !== 'function') return () => {};
    if (!listeners.has(channel)) listeners.set(channel, new Set());
    listeners.get(channel).add(cb);
    if (REPLAY_CHANNELS.has(channel) && lastByChannel.has(channel)) {
      const last = lastByChannel.get(channel);
      try { cb(last); } catch (e) { console.error('[bridge] replay error', channel, e); }
    }
    return () => {
      const s = listeners.get(channel);
      if (s) s.delete(cb);
    };
  }

  function invoke(channel, ...args) {
    const id = seq++;
    return new Promise((resolve, reject) => {
      pending.set(id, { resolve, reject });
      try {
        window.chrome.webview.postMessage({ kind: 'invoke', id, channel, args });
      } catch (e) {
        pending.delete(id);
        reject(e);
      }
    });
  }

  function localEditAction(action) {
    try {
      if (action === 'cut' || action === 'copy' || action === 'selectAll') {
        return Promise.resolve(document.execCommand(action));
      }
      if (action === 'paste') {
        return navigator.clipboard.readText().then((text) => {
          document.execCommand('insertText', false, text || '');
          return true;
        }).catch(() => false);
      }
    } catch (_) {}
    return Promise.resolve(false);
  }

  window.chrome.webview.addEventListener('message', (e) => {
    let msg = e.data;
    if (typeof msg === 'string') {
      try { msg = JSON.parse(msg); } catch (_) { return; }
    }
    if (!msg || typeof msg !== 'object') return;
    if (msg.kind === 'reply') {
      const p = pending.get(msg.id);
      if (p) { pending.delete(msg.id); p.resolve(msg.result); }
    } else if (msg.kind === 'event') {
      deliver(msg.channel, msg.payload);
    }
  });

  window.desktop = {
    getConfig: () => invoke('get-config'),
    getApps: () => invoke('get-apps'),
    getIcons: () => invoke('get-icons'),
    launchApp: (p, name) => invoke('launch-app', p, name),
    openMusic: () => invoke('open-music'),
    getDeviceInfo: () => invoke('get-device-info'),
    getQuickState: () => invoke('get-quick-state'),
    onQuickState: (cb) => subscribe('quick-state', cb),
    setVolume: (v) => invoke('set-volume', v),
    setBrightness: (v) => invoke('set-brightness', v),
    recordUsage: (u) => invoke('record-usage', u),
    getUsage: () => invoke('get-usage'),
    removeUsage: (p) => invoke('remove-usage', p),
    onUsageChanged: (cb) => subscribe('usage-changed', cb),
    onOpenSettings: (cb) => subscribe('open-settings', cb),
    getDisplayInfo: () => invoke('get-display-info'),
    onDisplayChanged: (cb) => subscribe('display-changed', cb),
    getSettings: () => invoke('get-settings'),
    setSetting: (key, val) => invoke('set-setting', key, val),
    clearWallpaper: () => invoke('clear-wallpaper'),
    onSettingsChanged: (cb) => subscribe('settings-changed', cb),
    showOriginalDesktop: () => invoke('show-original-desktop'),
    quit: () => invoke('quit'),
    setPages: (pages) => invoke('set-pages', pages),
    // 首屏阶段上报：skeleton（骨架可显示）/ interactive（核心交互可用）/ full（首屏完整）
    bootStage: (stage, detail) => invoke('boot-stage', stage, detail),
    // 渲染层未捕获异常 / 未处理拒绝上报（js/errors.js）-> 宿主日志 [renderer] 行
    rendererLog: (text) => invoke('renderer-log', text),
    editAction: (action) => localEditAction(action),
    getVersion: () => invoke('get-version'),
    checkUpdate: () => invoke('check-update'),
    openReleasePage: () => invoke('open-release-page'),
    pickWallpaper: () => invoke('pick-wallpaper'),
    getWallpaperPresets: () => invoke('get-wallpaper-presets'),
    setWallpaperPreset: (id) => invoke('set-wallpaper-preset', id),
    getWallpaperData: () => invoke('get-wallpaper-data'),
    onWallpaperChanged: (cb) => subscribe('wallpaper-changed', cb),
    onIconsReady: (cb) => subscribe('icons-ready', cb),
    // 后台重扫发现应用列表变化（首帧用的是磁盘缓存里的上一次结果）
    onAppsUpdated: (cb) => subscribe('apps-updated', cb),
    // 宿主网络代理层（仅白名单外网 GET：天气/定位）；渲染层本身无直接联网权限（CSP connect-src 'none'）
    httpGet: (url, timeoutMs) => invoke('http-get', url, timeoutMs),
    getMediaState: () => invoke('get-media-state'),
    onMediaState: (cb) => subscribe('media-state', cb),
    onMediaProgress: (cb) => subscribe('media-progress', cb),
    mediaCommand: (cmd) => invoke('media-command', cmd),
    getLyrics: (track) => invoke('get-lyrics', track),
  };
})();
