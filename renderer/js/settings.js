// 设置面板（三分类导航：外观 / 桌面 / 系统与隐私）
// 通过依赖注入访问主模块状态与动作；data.js / focus.js 是叶子模块，直接 import。
// 2026-01-01 从 app.js 搬出（原 L1911-2112）：函数体逐字节保持，仅整体缩进 2 格、musicMod.setLyricsEnabled( 改为 setLyricsEnabled(。
import { launch, getWallpaperCache, refreshWallTone } from './data.js';
import { markOpener, openPanelFocus, closePanelFocus, focusElement } from './focus.js';

export function createSettings(deps) {
  const { $, toast, setLyricsEnabled, showConfirm, enterOrganize, restoreAllCards, applyTimeWeather, openSearch, cardLight, cursorGlow } = deps;
  // ---------- 设置（三分类导航：外观 / 桌面 / 系统与隐私） ----------
  const SETTING_FIRST_FOCUS = { appearance: '#set-pick-wall', desktop: '#set-organize', system: '#set-show-desktop' };
  function setCategory(cat) {
    document.querySelectorAll('.set-nav-item').forEach(b => b.classList.toggle('is-active', b.dataset.cat === cat));
    document.querySelectorAll('.set-page').forEach(p => { p.hidden = p.dataset.cat !== cat; });
    const rows = document.querySelector('.set-page[data-cat="' + cat + '"] .set-rows');
    if (rows) rows.scrollTop = 0;
  }
  // 键盘/遥控确认切换分类后，焦点进入新页首个控件；鼠标点击则留在标签上（由点击事件区分）
  function focusCategoryFirst(cat) {
    const target = document.querySelector('#settings ' + SETTING_FIRST_FOCUS[cat]);
    if (!target || $('#settings').hidden || target.closest('[hidden]')) return false;
    return focusElement(target);
  }
  function openSettings() {
    markOpener();
    setCategory('appearance');
    $('#settings').hidden = false;
    openPanelFocus('#settings', '#set-pick-wall');
  }
  function closeSettings() {
    if ($('#settings').hidden) return;
    $('#settings').hidden = true;
    closePanelFocus();
  }
  $('#settings-close').addEventListener('click', closeSettings);
  $('#settings').addEventListener('click', (e) => { if (e.target.id === 'settings') closeSettings(); });
  document.querySelectorAll('.set-nav-item').forEach(b => b.addEventListener('click', (e) => {
    setCategory(b.dataset.cat);
    // detail===0：键盘 Enter / 遥控确认；>0：鼠标点击
    if (e.detail === 0) focusCategoryFirst(b.dataset.cat);
    else b.focus({ preventScroll: true });
  }));
  // 开关行整行可点：只代理 .switch 以外的区域（文字/说明/空白），开关本体交给 label 默认激活，避免重复切换
  document.querySelectorAll('#settings-panel .set-row').forEach((row) => {
    const input = row.querySelector('.switch input');
    if (!input) return;
    row.addEventListener('click', (e) => {
      if (e.target.closest('.switch')) return;
      input.click();
    });
  });
  function applyGlass(on) { document.body.classList.toggle('glass-blur', !!on); }
  function applySettings(s) {
    applyGlass(s.glass);
    document.body.classList.toggle('glass-dark', !!s.darkGlass);
    refreshWallTone(); // 曜黑基材恒用白字，切换后重算壁纸亮度自适应（wall-light/wall-top-light）
    document.body.classList.toggle('no-glow', !s.glow);
    cardLight.setEnabled(!!s.glow);
    cursorGlow.setEnabled(!!s.glow);
  }
  function populateSettings(s) {
    $('#set-glass').checked = s.glass;
    $('#set-dark-glass').checked = !!s.darkGlass;
    $('#set-glow').checked = s.glow;
    $('#set-autostart').checked = s.autostart;
    $('#set-fullscreen').checked = !!s.fullscreen;
    $('#set-lyrics').checked = s.lyrics !== false;
    $('#set-show-weather').checked = s.showTimeWeather !== false;
    setLyricsEnabled(s.lyrics !== false);
    applyTimeWeather(s.showTimeWeather !== false);
    refreshThumb();
  }
  $('#set-restore-cards').addEventListener('click', restoreAllCards);
  $('#set-organize').addEventListener('click', () => { closeSettings(); enterOrganize(); });
  function refreshThumb() {
    const d = getWallpaperCache(); // 与壁纸层共享缓存，不再重复走 IPC 传输整幅壁纸
    const thumb = $('#set-thumb');
    if (!d) {
      thumb.src = 'data:image/svg+xml;utf8,' + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 86 48"><rect width="86" height="48" fill="#241b36"/><circle cx="64" cy="14" r="7" fill="#f7e8cd"/><polygon points="0,40 20,26 40,38 60,24 86,36 86,48 0,48" fill="#372c52"/></svg>');
    } else if (d.isVideo) {
      thumb.src = 'data:image/svg+xml;utf8,' + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 86 48"><rect width="86" height="48" fill="#1a1b22"/><text x="43" y="30" font-size="18" text-anchor="middle" fill="#fff">🎬</text></svg>');
    } else {
      thumb.src = d.url; // matetv-wallpaper:// 流式 URL，与壁纸层同一来源
    }
  }
  // 关键开关：宿主落盘失败时返回 saved:false。不能只把开关停在新状态——
  // 那等于告诉用户"已保存"，重启后会弹回。这里按宿主回的权威值回滚并明确提示。
  function setToggle(key, el) {
    const want = el.checked;
    const settle = (s) => {
      if (!s || s.saved !== false) return;
      const truth = s[key];
      if (typeof truth === 'boolean') el.checked = truth;
      // 界面只给可读结论，具体原因（stage + 系统错误）进日志，避免把 EACCES 这类字符串甩给用户
      toast('设置未保存，请重试');
      console.error('[settings] save failed key=' + key + ' err=' + (s.saveError || ''));
    };
    try {
      window.desktop.setSetting(key, want).then(settle).catch((e) => {
        el.checked = !want;
        toast('设置未保存，请重试');
        console.error('[settings] setSetting rejected key=' + key + ': ' + (e && e.message));
      });
    } catch (e) {
      el.checked = !want;
      toast('设置未保存，请重试');
      console.error('[settings] setSetting threw key=' + key + ': ' + (e && e.message));
    }
  }
  $('#set-glass').addEventListener('change', (e) => setToggle('glass', e.target));
  $('#set-dark-glass').addEventListener('change', (e) => setToggle('darkGlass', e.target));
  $('#set-glow').addEventListener('change', (e) => setToggle('glow', e.target));
  $('#set-autostart').addEventListener('change', (e) => setToggle('autostart', e.target));
  $('#set-fullscreen').addEventListener('change', (e) => setToggle('fullscreen', e.target));
  $('#set-lyrics').addEventListener('change', (e) => setToggle('lyrics', e.target));
  $('#set-show-weather').addEventListener('change', (e) => setToggle('showTimeWeather', e.target));
  $('#set-quit').addEventListener('click', () => window.desktop.quit());
  $('#set-check-update').addEventListener('click', async (e) => {
    const btn = $('#set-check-update');
    if (btn.disabled) return;
    btn.disabled = true;
    btn.textContent = '检查中…';
    let r = null;
    try { r = await window.desktop.checkUpdate(); } catch { /* 走失败分支 */ }
    btn.disabled = false;
    if (r && r.ok && r.available) {
      btn.textContent = '发现新版';
      showConfirm(e.clientX, e.clientY, {
        title: '发现新版本 v' + r.latest,
        desc: '当前版本 v' + r.current + '，到 GitHub 下载新安装包，覆盖安装即可',
        ok: '前往下载',
        fn: () => window.desktop.openReleasePage(),
      });
    } else if (r && r.ok) {
      btn.textContent = '已是最新';
      toast('当前已是最新版本 v' + r.current);
    } else {
      btn.textContent = '重试';
      toast('检查更新失败，请稍后重试');
    }
  });
  $('#set-pick-wall').addEventListener('click', () => window.desktop.pickWallpaper());
  $('#set-default-wall').addEventListener('click', () => window.desktop.clearWallpaper());
  $('#set-show-desktop').addEventListener('click', () => { closeSettings(); window.desktop.showOriginalDesktop(); });
  $('#set-win-network').addEventListener('click', () => launch('ms-settings:network-wifi', '网络'));
  $('#set-win-bt').addEventListener('click', () => launch('ms-settings:bluetooth', '蓝牙'));
  $('#set-reset').addEventListener('click', (e) => {
    showConfirm(e.clientX, e.clientY, {
      title: '重置外观设置',
      desc: '毛玻璃、曜黑玻璃基材和指针光晕会恢复开启，壁纸和首页布局不受影响。',
      ok: '重置', danger: true,
      fn: async () => {
        // 只复位外观开关；首页布局由「恢复首页布局」独立负责，重置不触碰壁纸/拓展页/应用排序
        let results;
        try {
          results = await Promise.all([
            window.desktop.setSetting('glass', true),
            window.desktop.setSetting('darkGlass', true),
            window.desktop.setSetting('glow', true),
          ]);
        } catch (e) {
          console.error('[settings] reset invoke failed: ' + (e && e.message));
          toast('外观设置未保存，请重试');
          return;
        }
        // 三个关键开关都返回 saved:false 才代表未落盘；宿主会把内存值回滚并广播权威状态
        if (results.some((r) => r && r.saved === false)) {
          console.error('[settings] reset save failed: ' + results.map((r) => (r && r.saveError) || '').join(' | '));
          toast('外观设置未保存，请重试');
          return;
        }
        toast('已重置外观设置');
      },
    });
  });
  window.desktop.onSettingsChanged((s) => {
    window.__settingsSnapshot = s;   // 供外部取证读取（同 __bootProbe），不影响渲染
    applySettings(s); populateSettings(s);
  });
  addEventListener('wallpaper-ready', refreshThumb); // 壁纸加载/更换后同步缩略图
  addEventListener('wallpaper-ready', () => { renderWallpaperPresets(); }); // 选本地图片/恢复默认后同步内置壁纸选中态

  // 内置壁纸缩略图：首次进入设置时载入 5 张随包壁纸，点击即设为当前壁纸
  async function renderWallpaperPresets() {
    const box = $('#set-wall-presets');
    if (!box || typeof window.desktop.getWallpaperPresets !== 'function') return;
    try {
      const [presets, s] = await Promise.all([window.desktop.getWallpaperPresets(), window.desktop.getSettings()]);
      box.textContent = '';
      const label = document.createElement('span');
      label.className = 'set-presets-label'; label.textContent = '内置壁纸';
      box.appendChild(label);
      for (const p of presets) {
        const b = document.createElement('button');
        b.className = 'wall-preset' + (s.wallpaper === p.path ? ' active' : '');
        b.title = p.name; b.dataset.id = p.id;
        b.setAttribute('aria-label', `使用壁纸：${p.name}`);
        const img = document.createElement('img');
        img.src = p.url; img.alt = p.name;
        b.appendChild(img);
        b.addEventListener('click', async () => {
          const ok = await window.desktop.setWallpaperPreset(p.id);
          if (!ok) return toast('内置壁纸不可用');
          box.querySelectorAll('.wall-preset').forEach(x => x.classList.toggle('active', x === b));
          toast(`已切换壁纸：${p.name}`);
        });
        box.appendChild(b);
      }
    } catch (e) { console.warn('[wallpaper] presets failed', e); }
  }
  renderWallpaperPresets();

  return { open: openSettings, close: closeSettings, apply: applySettings, populate: populateSettings };
}
