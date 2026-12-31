// 应用抽屉（搜索 + 三目标添加模式）
// 通过依赖注入访问主模块状态与动作，避免与 app.js 全局状态耦合。
const PICK_TITLES = { page: '添加到拓展页', dock: '自定义常驻 Dock', music: '更换音乐应用' };

export function createDrawer(deps) {
  const {
    $, icon, zoneTitle, pathsOf, dockFreqApps, DOCK_MAX,
    getMusicApps, knownPaths, folderApps, allApps, makeTile,
    clearMusicApp, setMusicApp, addAppToPage, addVideoApp,
    addDockApp, removeDockApp, addFolderApp, launchApp,
    markOpener, openPanelFocus, closePanelFocus, isOrganizing,
  } = deps;
  let drawerQuery = '';
  let pickTarget = null; // null | 'page' | 'dock' | 'folder' | 'video' | 'music'
  let drawerT = 0;
  const pickTitle = (target) => (target === 'folder' || target === 'video')
    ? `添加到${zoneTitle(target)}` : PICK_TITLES[target];

  function buildDrawer() {
    const grid = $('#drawer-grid');
    const dockMode = pickTarget === 'dock';
    const musicMode = pickTarget === 'music';
    const dockSet = new Set(dockMode ? pathsOf(dockFreqApps()) : []);
    const musicApps = getMusicApps();
    // 显式指定且仍已安装的应用算“已选中”；未指定时高亮落在「自动匹配」行
    const explicitMusic = !!(musicApps && musicApps.length);
    const pickedMusic = musicMode && explicitMusic
      ? ((musicApps || []).find(p => p && knownPaths().has(p)) || null)
      : null;
    grid.classList.toggle('dock-picker', dockMode);
    grid.classList.toggle('music-picker', musicMode);
    if (dockMode) $('#drawer-title').textContent = `常驻 Dock ${dockSet.size}/${DOCK_MAX}`;
    grid.innerHTML = '';
    if (musicMode) {
      const autoApp = folderApps('music')[0] || null;
      const autoOn = !explicitMusic;
      const auto = document.createElement('button');
      auto.type = 'button';
      auto.className = 'drawer-auto' + (autoOn ? ' is-picked' : '');
      auto.title = autoOn ? '当前为自动匹配' : '取消指定应用，恢复按内置顺序自动匹配';
      auto.setAttribute('aria-pressed', String(autoOn));
      auto.innerHTML = `<span class="drawer-auto-ico">${icon('refresh')}</span><span class="drawer-auto-main"><span class="drawer-auto-title">自动匹配</span><span class="drawer-auto-sub"></span></span><span class="drawer-auto-check">✓</span>`;
      auto.querySelector('.drawer-auto-sub').textContent = autoApp
        ? `按内置顺序匹配，当前匹配到：${autoApp.name}`
        : '按内置顺序匹配；当前未找到音乐应用，将打开 Windows 音乐库';
      auto.addEventListener('click', () => { if (autoOn) return; closeDrawer(); clearMusicApp(); });
      grid.appendChild(auto);
    }
    const q = drawerQuery.trim().toLowerCase();
    const list = allApps().filter(a => !q || a.name.toLowerCase().includes(q));
    for (const app of list) {
      const b = document.createElement('button');
      b.className = 'drawer-app';
      b.dataset.path = app.path;   // 便于定位/测试与后续扩展
      b.dataset.name = app.name;
      if (dockMode) {
        const selected = dockSet.has(app.path);
        b.classList.toggle('is-dock', selected);
        b.setAttribute('aria-pressed', String(selected));
        b.title = selected ? '点击移出常驻 Dock' : '点击加入常驻 Dock';
      } else if (musicMode) {
        const selected = pickedMusic === app.path;
        b.classList.toggle('is-picked', selected);
        b.setAttribute('aria-pressed', String(selected));
        b.title = selected ? '当前音乐卡应用' : '设为音乐卡应用';
      }
      b.appendChild(makeTile(app));
      const s = document.createElement('span');
      s.textContent = app.name;
      b.appendChild(s);
      b.addEventListener('click', () => {
        if (pickTarget === 'page') addAppToPage(app);
        else if (pickTarget === 'video') addVideoApp(app);
        else if (dockMode) {
          const changed = dockSet.has(app.path) ? removeDockApp(app) : addDockApp(app);
          if (!changed) return;
          const top = grid.scrollTop;
          buildDrawer();
          grid.scrollTop = top;
          [...grid.querySelectorAll('.drawer-app')].find(el => el.dataset.path === app.path)?.focus({ preventScroll: true });
        }
        else if (pickTarget === 'folder') addFolderApp(app);
        else if (pickTarget === 'music') {
          if (pickedMusic === app.path) return; // 已是当前指定应用：保持抽屉，不重复写配置/提示
          closeDrawer(); setMusicApp(app);
        }
        else { launchApp(app); closeDrawer(); }
      });
      grid.appendChild(b);
    }
    if (!list.length) {
      const d = document.createElement('div');
      d.className = 'drawer-empty';
      d.textContent = `没有匹配「${drawerQuery}」的应用`;
      grid.appendChild(d);
    }
  }

  $('#drawer-search').addEventListener('input', (e) => {
    drawerQuery = e.target.value;
    clearTimeout(drawerT); // 逐字符重绘整个网格开销大，合并为一次
    drawerT = setTimeout(buildDrawer, 120);
  });

  function openDrawer(target) {
    markOpener();
    pickTarget = target || null;
    $('#drawer-title').textContent = pickTarget ? pickTitle(pickTarget) : '全部应用';
    $('#drawer').hidden = false;
    $('#organize-bar').hidden = true; // 抽屉打开时避免整理工具条遮挡标题与搜索栏
    const search = $('#drawer-search');
    search.placeholder = pickTarget === 'dock' ? '搜索全部应用，点击添加或移除…'
      : pickTarget === 'music' ? '搜索应用，点击设为音乐卡应用…' : '搜索应用…';
    $('#drawer-close').title = pickTarget === 'dock' || pickTarget === 'music' ? '完成 (Esc)' : '关闭 (Esc)';
    if (drawerQuery) { drawerQuery = ''; search.value = ''; } // 每次打开回到全量列表
    buildDrawer(); // 模式会改变每行的点击行为与选中态，打开时始终重建
    openPanelFocus('#drawer', search, true); // 抽屉始终先聚焦搜索框
  }

  function closeDrawer() {
    if ($('#drawer').hidden) return;
    $('#drawer').hidden = true;
    pickTarget = null;
    $('#organize-bar').hidden = !isOrganizing();
    closePanelFocus();          // 隐藏后再归还焦点，避免焦点落到 body
  }

  $('#drawer-close').addEventListener('click', closeDrawer);
  $('#drawer').addEventListener('click', (e) => { if (e.target.id === 'drawer') closeDrawer(); });
  return { build: buildDrawer, open: openDrawer, close: closeDrawer };
}
