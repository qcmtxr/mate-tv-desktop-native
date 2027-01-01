// 音乐卡 + 歌词：SMTC 媒体状态、播放/暂停/切歌（mediaEpoch 乐观更新与回滚）、LRC 解析 / 进度同步 / 悬停高亮
// 通过依赖注入访问主模块状态与动作，避免与 app.js 全局状态耦合。
// 2026-01-01 从 app.js 搬出（原 L858-860 / L1017-1433 / L1607-1656）：函数体逐字节保持，仅整体缩进 2 格、
// icons[...] 改为 icons()[...]（icons 以 getter 注入，同 drawer.js 的 knownPaths()）。
export function createMusic(deps) {
  const { $, icon, icons, currentMusicApp, launchApp } = deps;
  let media = { has: false };  // SMTC 当前媒体会话（主进程推送；has:false = 无播放态）
  let mediaEpoch = 0;          // 媒体状态版本号：用于校验乐观切换是否收到真实回执
  let toggleTimer = 0;

  const ICO_MUSIC_OPEN = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M8 16L16 8M9.5 8H16v6.5"/></svg>';
  const ICO_MUSIC_PLAY = '<svg viewBox="0 0 24 24" fill="currentColor"><path d="M8 5v14l11-7z"/></svg>';
  const ICO_MUSIC_PAUSE = '<svg viewBox="0 0 24 24" fill="currentColor"><path d="M7 5h3.4v14H7zM13.6 5H17v14h-3.4z"/></svg>';
  let musicTrackKey = '';
  let musicTrackTimer = 0;
  let musicIconBroken = '';
  // ---------- 音乐卡歌词（0.1.7）：主进程联网匹配，渲染层只解析/同步，不直接访问网络 ----------
  let lyricsEnabled = true;         // 设置面板「歌词匹配」，来自 getSettings().lyrics（默认开启）
  let lyricsTrackKey = '';
  let lyricsFillSig = '';
  let lyricsSeq = 0;                // 曲目/开关变化时自增，丢弃过期请求回执
  let lyricsState = { status: 'idle', mode: '', lines: [], duration: 0 }; // status: idle|loading|ready|none
  let lyricsActiveIdx = -1;
  let lyricsClock = null;           // { pos, at, playing }：暂停冻结，播放按经过时间外推
  let lyricsTimer = 0;
  let progressTimer = 0;            // 无时间轴会话（dur=0）的进度重绘定时器（500ms）
  function mediaActive() {
    return !!(media && media.has && (media.status === 'playing' || media.status === 'paused' || media.status === 'changing'));
  }
  function sendMediaCommand(cmd) {
    if (!media || !media.has) return;
    if (cmd === 'toggle' && media.canPlayPause === false) return; // 会话不支持播放/暂停：不假装可切换
    window.desktop.mediaCommand(cmd);
    // 播放/暂停先乐观更新，不等下一轮 SMTC 轮询；随后到达的真实状态会覆盖纠正
    if (cmd === 'toggle' && (media.status === 'playing' || media.status === 'paused')) {
      media = { ...media, status: media.status === 'playing' ? 'paused' : 'playing' };
      const epoch = ++mediaEpoch;
      renderMusicCard();
      clearTimeout(toggleTimer);
      // 通用播放器兼容：部分软件接受命令但不刷新 SMTC / 不支持切换，超时用主进程最新真实状态回滚，避免图标卡在乐观态
      toggleTimer = setTimeout(async () => {
        if (epoch !== mediaEpoch) return;
        try {
          const s = await window.desktop.getMediaState();
          if (epoch !== mediaEpoch || !s) return;
          media = s.has ? s : { has: false };
          renderMusicCard();
        } catch { /* 忽略：下一轮状态推送会纠正 */ }
      }, 1300);
    }
  }
  // 音乐卡是单例节点：缓存引用。卡片被删除时节点只是移出 DOM（仍可复用），
  // 若每次都用 $('#home-music') 重新查询，节点移出后就永远取不回来，「恢复首页布局」会失效。
  let musicCardEl = null;
  function musicCard() {
    if (!musicCardEl) musicCardEl = $('#home-music');
    return musicCardEl;
  }
  // 音乐卡唯一渲染入口（宽卡 v5，无遮罩）：只做节点内容与状态类增量更新；进度另有 updateMusicProgress() 轻量路径
  function renderMusicCard() {
    const card = musicCard();
    // 卡片已从布局移除（用户删除了音乐卡）：跳过渲染，避免对已脱离 DOM 的节点取属性抛错
    if (!card || !card.isConnected) return;
    const musicApp = currentMusicApp();
    const active = mediaActive();
    const playing = active && media.status === 'playing';
    const paused = active && media.status === 'paused';
    const coverImg = $('#music-cover');
    const neutral = $('#music-neutral');
    const record = $('#music-record');
    const appIco = $('#music-app-icon');
    const appNote = $('#music-record-note');
    const hasCover = !!(active && media.thumb);
    const iconSrc = (musicApp && musicIconBroken !== musicApp.path) ? (icons()[musicApp.path] || '') : '';

    // 曲目键变化（切歌 / 进出播放态）：重置歌词视图并丢弃旧请求回执
    const lyrKey = active ? lyricsTrackKeyOf() : '';
    if (lyrKey !== lyricsTrackKey) {
      lyricsTrackKey = lyrKey;
      lyricsSeq++;
      lyricsState = { status: 'idle', mode: '', lines: [], duration: 0 };
      lyricsActiveIdx = -1;
      lyricsFillSig = '';
      stopLyricsTimer();
      lyricsClock = null;
    }

    card.classList.toggle('is-active', active);
    card.classList.toggle('is-playing', playing);
    card.classList.toggle('is-paused', paused);
    card.classList.toggle('has-cover', hasCover);

    // 播放态：有封面 → 左侧清晰圆角封面；无封面 → 中性渐变封面（绝不借用无关应用图标）
    // 清透玻璃单卡：不做整卡模糊背景 / 深色 scrim / 底部渐变
    if (hasCover && coverImg.dataset.src !== media.thumb) {
      coverImg.dataset.src = media.thumb;
      coverImg.src = media.thumb;
    }
    coverImg.hidden = !hasCover;
    neutral.hidden = !active || hasCover;
    record.hidden = active;
    // launcher：已绑定/自动匹配到应用图标 → 唱片中心应用图标；无图标或未绑定 → 中性音符唱片
    if (!active) {
      if (iconSrc) {
        if (appIco.dataset.src !== iconSrc) {
          appIco.dataset.src = iconSrc;
          appIco.src = iconSrc;
        }
        appIco.hidden = false;
        appNote.hidden = true;
      } else {
        appIco.hidden = true;
        appNote.hidden = false;
      }
    }

    // 歌词常驻：仅播放态且确有歌词时显示（不再需要切换按钮，更不再隐藏封面）
    const lyrReady = !!(active && lyricsEnabled && lyricsState.status === 'ready' && lyricsState.lines.length);
    card.classList.toggle('has-lyrics', lyrReady);

    const name = active ? (media.title || '正在播放') : (musicApp ? musicApp.name : '音乐库');
    const sub = active
      ? ([media.artist, media.album].filter(Boolean).join(' · ') || '正在播放')
      : (musicApp ? '点击打开音乐应用' : '浏览本地音乐');
    const tag = $('#music-tag');
    let statusText = '';
    if (active) statusText = media.status === 'playing' ? '播放中' : media.status === 'paused' ? '已暂停' : '切换中';
    if (active) {
      tag.textContent = statusText;
      tag.title = '';
    } else {
      tag.textContent = musicApp ? '' : '未绑定';
      tag.title = musicApp ? '' : '未匹配到音乐应用，将打开 Windows 音乐库';
    }
    // 播放态的状态改由封面右上角的状态点表达：隐藏文字胶囊但保留 textContent（读屏/冒烟读取），
    // 也隐藏整行 .mc-top，避免空胶囊占 22px 高；只有 launcher 未绑定态需要这枚小提示。
    tag.hidden = active || !!musicApp;
    if (tag.parentElement) tag.parentElement.hidden = tag.hidden;

    const nameEl = $('#music-name'), subEl = $('#music-sub');
    nameEl.textContent = name;
    subEl.textContent = sub;
    nameEl.title = name;
    subEl.title = sub;

    const playBtn = $('#music-play');
    const mode = active ? (media.status === 'playing' ? 'pause' : 'play') : 'open';
    const openLabel = musicApp ? '打开应用' : '打开音乐库';
    const htmlKey = mode + '|' + (mode === 'open' ? openLabel : '');
    if (playBtn.dataset.htmlKey !== htmlKey) {
      playBtn.dataset.htmlKey = htmlKey;
      playBtn.innerHTML = mode === 'open'
        ? `${ICO_MUSIC_OPEN}<span class="mc-play-label">${openLabel}</span>`
        : (mode === 'pause' ? ICO_MUSIC_PAUSE : ICO_MUSIC_PLAY);
    }
    playBtn.dataset.mode = mode;
    const playTitle = mode === 'pause' ? '暂停' : mode === 'play' ? '播放' : (musicApp ? `打开 ${musicApp.name}` : '打开 Windows 音乐库');
    playBtn.title = playTitle;
    playBtn.setAttribute('aria-label', playTitle);
    playBtn.disabled = active && media.canPlayPause === false;

    const prevBtn = $('#music-prev'), nextBtn = $('#music-next');
    if (prevBtn) prevBtn.hidden = !(active && media.canPrev);
    if (nextBtn) nextBtn.hidden = !(active && media.canNext);

    // 进度区：仅播放态显示；render 时全量对齐一次，之后由 onMediaProgress 增量刷宽度/时间
    $('#music-progress').hidden = !active;
    if (active) updateMusicProgress();
    syncProgressTimer();

    // 歌词块显隐与内容（增量更新，不重建节点）；显示时同步时钟推进高亮
    const lyrView = $('#music-lyrics-view');
    if (lyrView) lyrView.hidden = !lyrReady;
    if (lyrReady) fillLyricsView();
    syncLyricsClock();

    // 仅播放时懒加载：还没有结果（idle）才请求，loading/ready/none 均不重复请求
    if (active && lyricsState.status === 'idle') maybeRequestLyrics();

    // 切歌淡入：仅曲目/封面/绑定变化时触发，暂停/恢复与进度 tick 不重挂
    const trackKey = active
      ? ['play', media.title || '', media.artist || '', media.album || '', media.app || '', hasCover ? 'c' : 'n'].join('\u001f')
      : ['launcher', musicApp ? musicApp.path : ''].join('\u001f');
    if (trackKey !== musicTrackKey) {
      musicTrackKey = trackKey;
      restartMusicTrackIn();
    }

    const aria = active
      ? `音乐 · ${statusText}：${name}${media.artist ? ' - ' + media.artist : ''}`
      : (musicApp ? `音乐 · ${musicApp.name}` : '音乐 · 未绑定');
    if (card.getAttribute('aria-label') !== aria) card.setAttribute('aria-label', aria);
  }
  // m:ss；未知/直播时长按 0 处理（不显示 NaN/负值）
  function formatMediaTime(ms) {
    const total = Math.max(0, Math.round((Number(ms) || 0) / 1000));
    const m = Math.floor(total / 60);
    const s = total % 60;
    return `${m}:${s < 10 ? '0' : ''}${s}`;
  }
  // 进度专用增量更新：只改进度条宽度、时间文本与 aria 值，不重建整卡、不碰封面
  // 有 SMTC 时间轴：用主进程推送的 pos/dur；无时间轴（dur=0，如网易云音乐）：
  // 位置由本地时钟 lyricsClock 推算，总时长借用歌词匹配返回的曲目时长；都没有则只显示已播时间 + 不确定进度条
  function updateMusicProgress() {
    const fill = $('#music-progress-fill'), timeEl = $('#music-time'), durEl = $('#music-duration'), bar = $('#music-bar'), wrap = $('#music-progress');
    if (!fill || !timeEl || !bar) return;
    const realDur = Math.max(0, Number(media.dur) || 0);
    const estDur = realDur <= 0 && lyricsState.status === 'ready' ? Math.max(0, Number(lyricsState.duration) || 0) : 0;
    const dur = realDur > 0 ? realDur : estDur;
    const rawPos = realDur > 0 ? Math.max(0, Number(media.pos) || 0) : Math.max(0, lyricsPosition());
    const pos = dur > 0 ? Math.min(rawPos, dur) : rawPos;
    const pct = dur > 0 ? Math.max(0, Math.min(100, (pos / dur) * 100)) : 0;
    const width = pct.toFixed(2) + '%';
    if (fill.style.width !== width) fill.style.width = width;
    const elapsed = formatMediaTime(pos);
    const durText = dur > 0 ? formatMediaTime(dur) : '';
    const text = dur > 0 ? `${elapsed} / ${durText}` : elapsed;
    if (timeEl.textContent !== elapsed) timeEl.textContent = elapsed;
    if (durEl && durEl.textContent !== durText) durEl.textContent = durText;
    if (wrap) wrap.classList.toggle('is-indeterminate', dur <= 0);
    const now = String(Math.round(pct));
    if (bar.getAttribute('aria-valuenow') !== now) bar.setAttribute('aria-valuenow', now);
    if (bar.getAttribute('aria-valuetext') !== text) bar.setAttribute('aria-valuetext', text);
  }
  // 无时间轴会话不会收到主进程 progress 推送：播放态每 500ms 用本地时钟刷新一次进度显示（只改宽度/文本）
  function syncProgressTimer() {
    const need = !!(mediaActive() && media.status === 'playing' && !(Number(media.dur) > 0));
    if (!need) {
      if (progressTimer) { clearInterval(progressTimer); progressTimer = 0; }
      return;
    }
    if (progressTimer) return;
    progressTimer = setInterval(() => {
      if (!mediaActive() || media.status !== 'playing' || Number(media.dur) > 0) { syncProgressTimer(); return; }
      updateMusicProgress();
    }, 500);
  }
  function restartMusicTrackIn() {
    const els = [...document.querySelectorAll('#music-art, .mc-meta')];
    for (const el of els) {
      el.classList.remove('track-in');
      void el.offsetWidth; // 强制回流以重启动画
      el.classList.add('track-in');
    }
    // 动画结束后摘掉 track-in：窗口被遮挡/动画被节流时也不会让标题与封面卡在 opacity:0
    clearTimeout(musicTrackTimer);
    musicTrackTimer = setTimeout(() => { for (const el of els) el.classList.remove('track-in'); }, 460);
  }
  // ---------- 歌词：LRC 解析、进度同步与懒加载（详见 main/lyrics.js 提供数据） ----------
  function lyricsTrackKeyOf() {
    if (!mediaActive() || !media.title) return '';
    return [media.title, media.artist || '', media.album || '', Math.round((Number(media.dur) || 0) / 1000)].join('\u001f');
  }
  // 制作信息行（作词/作曲/编曲/混音…）不作为歌词展示：网易云等 LRC 常把 credits 带时间戳放在开头
  const LYRIC_CREDIT_RE = /^(词|曲|作词|作曲|编曲|混音|混音师|制作人|制作|出品|出品方|监制|和声|和声编写|人声编辑|录音|录音师|录音室|母带|母带工程师|吉他|贝斯|鼓|架子鼓|弦乐|键盘|钢琴|封面|发行|企划|统筹|母带处理|Produced\s*by|Written\s*by|Composed\s*by|Arranged\s*by|Mixed\s*by|Mastered\s*by|Lyrics\s*by|Lyricist|Composer|Arranger|Vocals|Backing\s*Vocals|OP|SP)[^:：]{0,24}[:：]/i;
  // 解析 [mm:ss.xx] / [mm:ss:xx] / [mm:ss]（一行可带多个时间标签；忽略 [ar:..] 等元信息行）
  function parseLrc(synced) {
    const out = [];
    if (typeof synced !== 'string' || !synced) return out;
    for (const raw of synced.split(/\r?\n/)) {
      const tags = [...raw.matchAll(/\[(\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?\]/g)];
      if (!tags.length) continue;
      const text = raw.replace(/\[[^\]]*\]/g, '').trim();
      if (!text || LYRIC_CREDIT_RE.test(text)) continue;
      for (const m of tags) {
        const frac = m[3] ? Number(('0.' + m[3]).slice(0, 6)) : 0;
        out.push({ t: Math.round((Number(m[1]) * 60 + Number(m[2]) + frac) * 1000), text });
      }
    }
    out.sort((x, y) => x.t - y.t);
    return out.filter((l, i) => i === 0 || l.t !== out[i - 1].t || l.text !== out[i - 1].text).slice(0, 400);
  }
  function parsePlain(plain) {
    if (typeof plain !== 'string') return [];
    return plain.split(/\r?\n/).map(x => x.trim()).filter((x) => x && !LYRIC_CREDIT_RE.test(x)).slice(0, 24);
  }
  function lyricsNodeList() { return [...document.querySelectorAll('#music-lyrics .mc-lyric-line')]; }
  function lyricsDisplayed() {
    return !!(mediaActive() && lyricsEnabled && lyricsState.status === 'ready' && lyricsState.lines.length);
  }
  function stopLyricsTimer() { if (lyricsTimer) { clearInterval(lyricsTimer); lyricsTimer = 0; } }
  function startLyricsTimer() {
    stopLyricsTimer();
    if (!lyricsDisplayed() || lyricsState.mode !== 'synced') return;
    if (!mediaActive() || media.status !== 'playing') return;
    lyricsTimer = setInterval(syncLyricLine, 250);
  }
  // 播放位置：以最近一次 ≤1Hz progress tick 为基准，按经过时间外推；暂停冻结
  function lyricsPosition() {
    const dur = Math.max(0, Number(media.dur) || 0);
    let p = lyricsClock
      ? (lyricsClock.playing ? lyricsClock.pos + (performance.now() - lyricsClock.at) : lyricsClock.pos)
      : Math.max(0, Number(media.pos) || 0);
    p = Math.max(0, p);
    return dur > 0 ? Math.min(p, dur) : p;
  }
  function syncLyricsClock() {
    if (!mediaActive()) { lyricsClock = null; stopLyricsTimer(); return; }
    if (media.status === 'playing') {
      if (!lyricsClock) lyricsClock = { pos: Math.max(0, Number(media.pos) || 0), at: performance.now(), playing: true };
      else if (!lyricsClock.playing) { lyricsClock.playing = true; lyricsClock.at = performance.now(); } // 恢复：从冻结点继续，下一拍 progress 校正
      startLyricsTimer();
    } else {
      if (lyricsClock && lyricsClock.playing) { lyricsClock.pos = lyricsPosition(); lyricsClock.at = performance.now(); }
      if (!lyricsClock) lyricsClock = { pos: Math.max(0, Number(media.pos) || 0), at: performance.now(), playing: false };
      lyricsClock.playing = false;
      stopLyricsTimer();
    }
  }
  // 每次 progress tick（≤1Hz）校正歌词时钟；暂停态不推进
  function noteLyricsProgress() {
    if (!mediaActive()) return;
    const pos = Math.max(0, Number(media.pos) || 0);
    const dur = Math.max(0, Number(media.dur) || 0);
    lyricsClock = { pos: dur > 0 ? Math.min(pos, dur) : pos, at: performance.now(), playing: media.status === 'playing' };
    syncLyricLine();
  }
  function lyricIndexAt(lines, pos) {
    let lo = 0, hi = lines.length - 1, ans = 0; // 第一句前先停在首句，避免空白
    while (lo <= hi) {
      const mid = (lo + hi) >> 1;
      if (lines[mid].t <= pos) { ans = mid; lo = mid + 1; } else hi = mid - 1;
    }
    return ans;
  }
  // 同步歌词只改 5 个固定行里的 上一行/当前行/下一行 文本与类名（.is-prev 由 CSS 隐藏，只显示当前行+下一行）
  function updateSyncedLines(pos) {
    const lines = lyricsState.lines;
    if (!lines.length) return;
    const idx = lyricIndexAt(lines, pos);
    if (idx === lyricsActiveIdx) return;
    lyricsActiveIdx = idx;
    const nodes = lyricsNodeList();
    if (nodes.length !== 5) return;
    for (const [slot, item] of [[1, lines[idx - 1]], [2, lines[idx]], [3, lines[idx + 1]]]) {
      const n = nodes[slot];
      const text = item ? item.text : '';
      if (n.textContent !== text) n.textContent = text;
      n.classList.toggle('is-empty', !text);
      n.classList.toggle('is-cur', slot === 2);
      n.classList.toggle('is-prev', slot === 1);
      n.classList.toggle('is-next', slot === 3);
    }
    const cur = nodes[2];
    cur.classList.remove('lyric-in');
    void cur.offsetWidth; // 强制回流以重启动画
    cur.classList.add('lyric-in');
  }
  // 歌词视图填充：同步歌词用 3 行（上/当前/下），无时间轴歌词静态显示最多 5 行
  function fillLyricsView() {
    const wrap = $('#music-lyrics'), nodes = lyricsNodeList();
    if (!wrap || nodes.length !== 5) return;
    const mode = lyricsState.mode;
    const sig = [lyricsTrackKey, mode, lyricsState.lines.length, lyricsState.lines[0] ? lyricsState.lines[0].text : ''].join('|');
    if (sig === lyricsFillSig && wrap.dataset.mode === mode) {
      if (mode === 'synced') updateSyncedLines(lyricsPosition());
      return;
    }
    lyricsFillSig = sig;
    wrap.dataset.mode = mode;
    wrap.classList.toggle('is-synced', mode === 'synced');
    wrap.classList.toggle('is-plain', mode === 'plain');
    for (const n of nodes) n.classList.remove('is-unused', 'is-cur', 'is-prev', 'is-next', 'is-mid', 'is-empty', 'lyric-in');
    lyricsActiveIdx = -1;
    if (mode === 'synced') {
      nodes[0].classList.add('is-unused'); nodes[4].classList.add('is-unused');
      nodes[0].textContent = ''; nodes[4].textContent = '';
      updateSyncedLines(lyricsPosition());
    } else {
      // 无时间轴歌词：取中间段，同样只显示 当前行 + 下一行（is-prev 由 CSS 隐藏）
      nodes[0].classList.add('is-unused'); nodes[4].classList.add('is-unused');
      nodes[0].textContent = ''; nodes[4].textContent = '';
      const mid = Math.floor(lyricsState.lines.length / 2);
      for (const [slot, idx] of [[1, mid - 1], [2, mid], [3, mid + 1]]) {
        const n = nodes[slot], t = lyricsState.lines[idx] || '';
        if (n.textContent !== t) n.textContent = t;
        n.classList.toggle('is-empty', !t);
        n.classList.toggle('is-prev', slot === 1);
        n.classList.toggle('is-mid', slot === 2);
        n.classList.toggle('is-next', slot === 3);
      }
    }
  }
  function syncLyricLine() {
    if (!lyricsDisplayed() || lyricsState.mode !== 'synced') return;
    updateSyncedLines(lyricsPosition());
  }
  // 仅播放态懒加载：每个曲目最多请求一次；失败/无结果静默（切换按钮隐藏）
  function maybeRequestLyrics() {
    if (!lyricsEnabled) return;
    if (!mediaActive() || media.status !== 'playing') return;
    if (lyricsState.status === 'loading' || lyricsState.status === 'ready') return;
    const key = lyricsTrackKeyOf();
    if (!key || !media.title || !media.artist) { lyricsState = { status: 'none', mode: '', lines: [], duration: 0 }; return; }
    const seq = ++lyricsSeq;
    lyricsState = { status: 'loading', mode: '', lines: [], duration: 0 };
    window.desktop.getLyrics({
      title: media.title, artist: media.artist || '', album: media.album || '', duration: Number(media.dur) || 0,
    }).then((res) => {
      if (seq !== lyricsSeq || key !== lyricsTrackKey) return;
      const synced = parseLrc(res && res.synced);
      const plain = parsePlain(res && res.plain);
      const matchDur = Math.max(0, Number(res && res.duration) || 0);
      if (synced.length) lyricsState = { status: 'ready', mode: 'synced', lines: synced, duration: matchDur };
      else if (plain.length) lyricsState = { status: 'ready', mode: 'plain', lines: plain, duration: matchDur };
      else lyricsState = { status: 'none', mode: '', lines: [], duration: 0 };
      lyricsFillSig = '';
      lyricsActiveIdx = -1;
      renderMusicCard();
    }).catch(() => {
      if (seq !== lyricsSeq || key !== lyricsTrackKey) return;
      lyricsState = { status: 'none', mode: '', lines: [], duration: 0 };
      renderMusicCard();
    });
  }
  function setLyricsEnabled(on) {
    const next = on !== false;
    if (next === lyricsEnabled) return;
    lyricsEnabled = next;
    if (!next) {
      stopLyricsTimer();
    } else if (mediaActive() && (lyricsState.status === 'idle' || lyricsState.status === 'none')) {
      lyricsState = { status: 'idle', mode: '', lines: [], duration: 0 };
      maybeRequestLyrics();
    }
    renderMusicCard();
  }

  function openMusicHome() {
    const app = currentMusicApp();
    if (app) launchApp(app); else window.desktop.openMusic();
  }
  $('#home-music').addEventListener('click', (e) => {
    if (!e.target.closest('.mc-btn')) openMusicHome();
  });
  $('#home-music').addEventListener('keydown', (e) => {
    if (e.key !== 'Enter' && e.key !== ' ') return;
    if (e.target.closest('button')) return; // 卡内按钮由自身 click 处理（播放/暂停/切歌/打开）
    e.preventDefault(); openMusicHome();
  });
  $('#music-play').addEventListener('click', (e) => {
    e.stopPropagation();
    if (mediaActive()) sendMediaCommand('toggle'); else openMusicHome();
  });
  $('#music-prev').addEventListener('click', (e) => { e.stopPropagation(); sendMediaCommand('prev'); });
  $('#music-next').addEventListener('click', (e) => { e.stopPropagation(); sendMediaCommand('next'); });
  // 封面加载失败（损坏 data URL 等）：丢弃该封面，播放态回到中性渐变封面，不显示破图
  $('#music-cover').addEventListener('error', () => {
    const img = $('#music-cover');
    if (media && media.thumb && img.dataset.src === media.thumb) {
      media = { ...media, thumb: '' };
      renderMusicCard();
    }
  });
  // 音乐应用图标加载失败：launcher 唱片中心回退中性音符
  $('#music-app-icon').addEventListener('error', () => {
    const app = currentMusicApp(), img = $('#music-app-icon');
    if (app && img.dataset.src === (icons()[app.path] || '')) {
      musicIconBroken = app.path;
      renderMusicCard();
    }
  });
  // SMTC 状态由主进程推送：播放态切换成歌曲信息 + 封面 + 播放/暂停/切歌，空态回落到 launcher 态
  window.desktop.onMediaState((s) => {
    mediaEpoch++;
    clearTimeout(toggleTimer);
    media = (s && s.has) ? s : { has: false };
    renderMusicCard();
  });
  // 进度单独轻量推送：只更新宽度/时间文本，不重建卡片、不重发/重设封面
  window.desktop.onMediaProgress((p) => {
    if (!p || !mediaActive()) return;
    media = { ...media, pos: Number(p.pos) || 0, dur: Number(p.dur) || 0 };
    updateMusicProgress();
    noteLyricsProgress(); // 歌词时钟随 ≤1Hz 进度校正
    syncProgressTimer();  // 真实时间轴到达后停掉本地估算定时器
  });
  window.desktop.getMediaState().then((s) => { if (s && s.has && !media.has) { media = s; renderMusicCard(); } }).catch(() => {});

  return { card: musicCard, render: renderMusicCard, setLyricsEnabled, mediaActive, sendMediaCommand, openMusicHome };
}
