# MateTV Desktop —— WebView2 动效优化执行方案（交给执行 AI）

> 适用仓库：`D:\mate-tv-desktop\mate-tv-desktoprst`
> 方案生成与实测日期：2026-12-30
> 实测运行时：WebView2 Runtime `159.0.4402.78`（Chromium 159），视口 `inner=[1920,1080]`、`dpr=1`、舞台缩放 `s=1.25`
> 本方案全部结论基于本仓库源码核对与真机像素实测。执行时以仓库内当前文件为准；若行号发生偏移，先用文中给出的选择器/函数名锚点 Grep 定位。

---

## 0. 启动指令（用户可直接把本段连同本文件路径发给另一个 AI）

```text
请阅读 D:\mate-tv-desktop\mate-tv-desktoprst\docs\WebView2动效优化执行方案.md 和仓库根目录 AGENTS.md，严格按本方案依次执行批次 1（必做）和批次 2（必做）。批次 3 仅在批次 1、2 全部通过自定义像素验收、且仓库 evals/verify.py 无新增红项后执行。
硬性要求：
1) 一次只做一个批次，每批增量 diff 改动+删除行数合计 < 80 行；禁止改 evals/ 下任何文件（含不写 __pycache__），禁止调阈值、禁止 --make-golden，禁止顺手重构/改格式/升级依赖，禁止 git commit/push。
2) 工作区已有未提交的天气卡玻璃统一改动（renderer/css/style.css、renderer/js/data.js）和 .miora 改动，必须保留，禁止 git checkout/reset 或整文件覆盖还原它们；只能做增量 Edit，每批先把当前文件快照备份到 %TEMP% 下独立目录。
3) 每批先跑负向对照（未改代码前，本批自定义验收指标必须失败并记录数值），再实施代码，改完同步到 bin/renderer，跑正样本像素验收 + python -B evals/verify.py。自定义指标通过但 verify.py 出现新增红项，也算该批失败。
4) 任一正式批次失败：只用该批开工前备份恢复快照、重新同步 bin/renderer 并复测确认回到上一稳定状态，保留已通过的更早批次，记录失败测量值后停止，不要继续叠加后面的批次。
5) 最终只用中文按“可测指标”汇报：改动文件:行号、前后测量值、native-host.log 关键日志行、build/evals/*.png 证据截图路径、增量 diff 行数、verify.py 全量结果（明确指出仍红的历史红项）。禁止使用“更美观/更流畅/体验更好/更丝滑/顺手优化”等不可判定词汇。
所有测量辅助代码直接复用本文件附录 A 的纯 Python 脚本，不要引入 Pillow 或第三方依赖。
```

---

## 1. 仓库硬纪律与工作区保护（违反即作废）

1. **`evals/` 零改动、零字节码残留**
   - 禁止修改 `evals/verify.py`、`evals/criteria.yaml`、`evals/golden/*`、`evals/ab_test.py`，禁止调整阈值、禁止运行 `--make-golden`。
   - 所有 Python 调用一律用 `python -B`（或设置 `PYTHONDONTWRITEBYTECODE=1`），导入 `evals/verify.py` 或 `scripts/png_diff.py` 前确保 `sys.dont_write_bytecode = True`，**不得在 `evals/__pycache__` 或 `scripts/__pycache__` 留下新生成的 `.pyc`**。结束后用 `git status --short` 检查无未跟踪缓存文件。
2. **保护未提交的工作区成果**
   - 本任务开工前工作区已有未提交改动：
     - `renderer/css/style.css`、`renderer/js/data.js`（及已同步的 `bin/renderer/` 同名文件）：已完成并验证的“天气卡并入全局毛玻璃管线”改动。本方案批次 1 会再次编辑 `renderer/css/style.css`，**严禁用 `git checkout --`、整文件覆盖或 `git reset` 把天气卡改动冲掉**。
     - `检查并修复项目问题.miora`：与任务无关的历史二进制修改，**不要读取、不要还原、不要碰**。
   - 每批开工前把要改的源文件复制到 `%TEMP%\mate_motion_batchN_<时间戳>\` 做**批前快照**。单批增量行数用 `git diff --no-index --numstat <批前快照> <当前文件>` 计算（新增列 + 删除列合计必须 `< 80`；注意仓库原本就有的天气卡改动会计入对 HEAD 的总 diff，所以**必须对批前快照计算增量 diff**，而不是对 HEAD 计算）。
3. **证据与结论口径（来自 AGENTS.md）**
   - 写“已完成/已验证”必须附：前后测量值（ms / MB / 像素差比例 / 亮度标准差等）、日志行（含文件或日志行原文）或 `build/evals/*.png` 路径。
   - 禁止不可判定表述：“更美观”“更流畅”“体验更好”“更丝滑”“顺手优化”。只写可测量数值。
   - 禁止顺手重构、改引号/格式、重排 import、升级依赖、修改 `third_party/`。
4. **官方收尾口径的现实说明**
   - 理想收尾为 `python -B evals/verify.py` 输出 `ALL GREEN`（退出码 0）。但本仓库当前存在 3 项与动效无关的历史红项（`--make-golden` 禁动的前提下无法靠前端 CSS/JS 消除）：启动耗时（阈值 ≤550ms）、旧 golden 像素差（`glass=false` 对比亮白描边旧基准）、RSS 内存（阈值 ≤32MB）。
   - 作为参照，本方案编写时的 `verify.py` 实测为：启动中位数 `1126 ms`（样本 `[1119,1126,1285]`）、像素差 `28.988%`、RSS `45.9 MB`（红 3 项）；对比度 `8.062:1`、DPI 误差 `0.0`、主题闪白 `0`（通过项）。**每个执行 AI 必须自己在批次 0/批前重跑一次 `python -B evals/verify.py` 取得自己的改前基线**，不要把上述数值当作自己的改前数据，也不得因这 3 项历史红去改 `evals/`。
   - 未经用户明确要求，禁止 `git commit`、`git push`、发布版本。

---

## 2. 选型结论：WebView2 里哪些标准动效技术真正值得上、哪些明确不碰

本机 WebView2 为 Chromium 159，支持 WAAPI（Web Animations API）、CSS `linear()` 缓动（Chrome 113+）、CSS `@property`、View Transition API。但“支持”不等于“适合这个毛玻璃桌面”。结合本仓库已实测的渲染约束，选型如下：

### 2.1 本方案采用的技术（按优先级）

| 优先级 | 技术名（中文 / 英文标准名） | 作用位置 | 解决的真实问题（代码锚点） |
|---|---|---|---|
| **批次 1（P0）** | **合成器独占属性动画 + 遮罩伪元素分层**（Compositor-only Animation / Transform-only; Scrim Pseudo-element Separation） | `#drawer` / `#settings` / `#search-pop` 外层遮罩与 `::before` | 外层遮罩自身有 `rgba(5,5,12,.35)` 背景并在容器上做 `overlay-in`（`opacity: 0→1`），动画期间把内部玻璃面板纳入临时 backdrop root，实测搜索弹层打开中途玻璃模糊丢失（条纹标准差 `53.59` vs 稳定后 `6.03`） |
| **批次 2（P1）** | **可打断的 WAAPI 退场 / Materialization-Dematerialization 的 transform 近似 + 单调状态序号防竞态**（Interruptible Animation with WAAPI; Token-guarded State Transition） | 先做 `#control-pop` 单组件退出，验证通过才算完 | `closeControl()`（`app.js:2690-2694`）目前打开有 `pop-top` 弹簧入场（`style.css:1368`），关闭却直接 `hidden = true` 瞬切，开/关不对称。玻璃面板不做 opacity 淡出，只动 `transform` |
| **批次 3（P2，可选）** | **CSS `linear()` 物理阻尼弹簧缓动，仅作用于 transform 通道**（CSS Easing Level 2 `linear()` Spring Easing） | 当前挂 `transition: all` 却用过冲 `--ease-spring` 的小按钮（`style.css:1384-1389`） | `--ease-spring: cubic-bezier(.34, 1.32, .44, 1)` 配合 `transition: all` 会让颜色/背景/透明度等非 transform 属性也走过冲曲线；用物理阻尼 `linear()` 替换并限定到 `transform` |

### 2.2 评估后不采用的技术（排雷清单，禁止执行 AI 自行加进来）

1. **玻璃面板或其包裹层做 opacity 淡入淡出（典型 Materialization/Dematerialization）——禁止**
   - 代码事实：`style.css:1342-1345` 已有项目注释说明，自身或祖先 `opacity < 1` 会被 Chromium 当作 backdrop root，导致玻璃卡片 `backdrop-filter` 在动画期间取不到壁纸模糊，动画结束后才突然补上模糊。
   - 本方案已在当前代码上复现并量化：搜索弹层打开动画中，面板内部纯间隙采样带亮度标准差 `53.59`（12px 黑白条纹壁纸下条纹清晰透出），完全打开后降到 `6.03`（模糊正常）。证据图：`build/evals/anim_blurprobe_mid.png`（中途）与 `build/evals/anim_blurprobe_settled.png`（稳定后）。
   - 因此本方案所有玻璃面板的进/退场都**只允许 transform**（位移 + 轻微缩放），淡出淡入若要做只能放在**不含 `backdrop-filter` 子元素的独立伪元素（scrim）**上。
2. **逐帧插值 `backdrop-filter: blur(...)` 半径（“动态模糊半径”）——禁止**
   - 每帧都会触发 GPU 高斯重算，且本项目历史出现过毛玻璃管线竖直亮带问题（此前天气卡特殊壁纸副本管线的教训）。不要为了“Lensing 聚焦”去插值 blur 半径。
3. **在玻璃弹层或全屏桌面舞台上使用 View Transition API（`document.startViewTransition`）——禁止**
   - View Transition 捕获的是静态位图快照（`::view-transition-old/new`），过渡过程中快照不是实时毛玻璃，玻璃底下的壁纸/指针光斑不会在快照内实时模糊与折射。
   - 全屏根快照会覆盖 1920×1080 整个窗口并生成固定定位伪元素层，与桌面置底窗口的鼠标穿透、外层 `stage` 的 `zoom: var(--s)` 缩放叠加，容易出现截屏放大错位和输入拦截。收益不明确，风险高。
4. **Houdini `@property` 驱动的 conic-gradient 高光常驻扫光（Specular Highlights 循环扫光）——不采用**
   - `@property` 角度动画每帧触发 `background` 重绘（paint，非纯合成器），大面积玻璃卡片叠加高光扫光会增加持续 GPU 重绘；且项目规范明确反对“过度发光、堆叠装饰、无意义动画”。
5. **重造指针跟随 Interactive Illumination / Inner Glow——不采用**
   - 仓库已有 `#cursor-glow`（`style.css:852-859`、`index.html:17`），JS 在 `app.js:2456-2476` 实现了只在鼠标移动时运行 rAF、停稳 `≤0.08px` 自动停止、跟随 `body.no-glow` 关闭的 `translate3d` 光斑。这是现有成熟实现，禁止再叠一套重复指针重绘。
6. **拖拽排序 FLIP（First-Last-Invert-Play）——本方案暂缓**
   - 拖拽引擎在 `app.js:425-520`（`startDrag / placePlaceholder / moveDrag / finishDrag`），换位靠 `insertBefore(d.ph, ...)` 导致其他图标瞬跳，技术上确实适合 FLIP。
   - 但代码内有严格的坐标与尺寸约定：舞台使用 `zoom: var(--s)`，拖拽代理 ghost 有固化内联像素尺寸与 `--s` 补偿（`app.js:429`、`438-439` 注释专门警告累积放大 bug）。FLIP 读取 `getBoundingClientRect()`（屏幕 CSS px）再写入 `transform`（受 `zoom` 影响）极易踩坐标换算坑，且拖拽测试自动化复杂。**除非批次 1、2 全绿后用户明确要求追加拖拽 FLIP，否则本方案不动拖拽代码。**
7. **Win32 / DWM 对桌面置底窗口做位移或缩放动画——禁止**
   - 置底桌面窗口做窗口级移动/缩放会留下桌面残块并干扰用户真实桌面。只动 DOM 内部 `transform`。

---

## 3. 执行前必知的工程与测试事实（避免白跑和假通过）

1. **根目录 `renderer/` 与 `bin/renderer/` 是两份文件**
   - `bin/MateTV.exe` 运行时加载的是 **`bin/renderer/`**（`src/host/webview_host.cpp` 与 `scripts/build.py:159-163`）。
   - 本方案只改 CSS / 前端 JS，**不需要跑 `python scripts/build.py`**（全量编译 C++ 约 2.5–3 分钟，会 `rmtree` 重建 `bin/renderer` 与 `bin/assets`，还会覆写根目录 `启动原生版.bat`）。
   - 正确做法：每次改完 `renderer/css/style.css` 或 `renderer/js/app.js` 后，直接复制到对应 `bin/renderer/...` 并用 `Get-FileHash` 核对一致，再运行测试。
2. **测试玻璃效果必须设置 `SMOKE_KEEP_GLASS=1`**
   - `src/script_runtime/host_app/main_host.js:548` 中，`SMOKE_TEST=1` 会强制 `config.glass = false`、`config.fullscreen = false`；只有额外设置 `SMOKE_KEEP_GLASS=1` 才保留 `glass`。
   - 即使设了 `config.json` 的 `"fullscreen": true`，`SMOKE_TEST` 下抓帧 JSON 里 `settings.fullscreen` 仍可能报 `false`（实测如此），但视口 `inner=[1920,1080]`、窗口铺满屏幕。因此以 `.json` 的 `inner` 和 `settings.glass` 为准，不以 `settings.fullscreen` 判断桌面状态。
3. **抓帧钩子用法与三个实测坑**
   - `MATE_VERIFY_SHOTS="D:\abs\shot.png@2200"`（相对导航完成的毫秒偏移，`src/host/webview_host.cpp:1004-1036`）。每次**只放 1 个槽位**！原因：
     - 仓库 `PROBE.md:45` 记录“多帧取证首轮第二帧偶发不落盘，评测脚本一次只取一帧”；
     - 实测密集排多个槽位时，两张不同偏移的抓帧会出现**像素逐位完全相同**（`CapturePreview` 复用同帧或合并），不能拿多槽位抓连续动画轨迹。
   - **删除旧文件再跑**：若目标 `shot.png` 或 `.json` 已存在，运行前必须删除，避免 `wait_file` 立刻命中上一轮旧图（`PROBE.md:91` 记录的“自我维持的假通过”坑）。
   - **像素帧与 DOM JSON 存在约 0.2s 时间差**：宿主日志实测，`[verify] shot 0` 定时器在 `47.513` 触发，`[verify] capture preview hr=0` 在 `47.760` 完成，DOM JSON 在 `47.764` 写入（`webview_host.cpp:966-968` 与 `174-201`）。因此中途动画帧的几何位移必须从 **PNG 像素本身**测量；`.json` 里的 `getBoundingClientRect()` 快照只用于稳定态核对和状态守卫。
   - `.png.json` 的内容是 **JSON 字符串里再套一层 JSON**，需要 `json.loads` 两次（附录 A `load_dom` 已处理）。
   - 已知固化的自动点击钩子有 `MATE_VERIFY_UI_TOGGLE`（只支持 `lyrics/glow/glass/showTimeWeather/fullscreen` 五个设置开关，`webview_host.cpp:251-264`），**没有**打开搜索/控制中心的内置钩子，也没有任意 JS eval 环境变量。需要打开弹层或点击外部遮罩时，用附录 A 的 Win32 真实鼠标点击。
4. **真实鼠标点击必须先把测试窗口置前**
   - 被测窗口属于桌面置底层。脚本必须声明 DPI-aware（`import evals/verify.py` 时模块顶层已调用 `SetProcessDpiAwarenessContext(-4)`，见 `verify.py:80-88`），然后先 `SetWindowPos(hwnd, HWND_TOPMOST(-1), 0,0,0,0, SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE)` + `SetForegroundWindow(hwnd)`，再 `SetCursorPos` + `mouse_event` 点击。
   - 踩过的坑：只 `HWND_TOP` 不前台化时，第一下点击只激活窗口不触发按钮；只设普通置顶而不检查 pid 时可能点到残留进程。务必核对 `GetWindowThreadProcessId(hwnd)` 属于当前 `app.proc.pid`。
   - 测试期间会短暂占用真实鼠标（每次采样 3–8 秒），所有测试**严格串行**（全局单实例互斥体 `Local\MateTVDesktopWin32HostMutex`）。
5. **退出与桌面清理（不留残块、不留进程）**
   - 关闭应用必须调用 `app.close()`（内部发 `WM_MT_QUIT` 并等待进程退出，`verify.py:229-239`）。**禁止发 `WM_CLOSE`**——它只会最小化到托盘（`PROBE.md:32`）。
   - 测试脚本 `finally` 中，在 `app.close()` **之前**把窗口 `SetWindowPos(hwnd, HWND_NOTOPMOST(-2), 0,0,0,0, SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE)` 取消置顶（防止窗口退出慢时留在前台挡桌面），然后调用 `RedrawWindow(None, None, None, 0x0185)` 刷新桌面；关闭后确认 `Get-Process MateTV*` 无本次残留（必要时调用 `V.kill_stray()` 前先核对没有用户自己开的正式 MateTV 实例——默认评测串行环境下可直接用 `V.kill_stray()`）。临时 `ud` 目录删除。
   - **不要修改用户真实桌面窗口的位置/尺寸**。只做 `SWP_NOMOVE | SWP_NOSIZE` 的 Z 序调整。
6. **需要运行时确认某个 Web 特性时，允许“临时日志探针”，但验收前必须删除**
   - 页面 `console.log(...)` 会经宿主写入 `%LOCALAPPDATA%\MateTVDesktop\native-host.log`，行前缀为 `[js:info]`（例如 `[js:info] [cleanup] flush`）。
   - 例如要确认 `CSS.supports('transition-timing-function', 'linear(0, 0.5, 1)')` 或 `matchMedia('(prefers-reduced-motion: reduce)').matches` 的真实值，可临时在 JS 中打印 `console.log('[motion-check] cssLinear=' + CSS.supports(...))`，读取 `app.blob()` 中的该行日志作为证据。
   - **验收结束前必须删掉所有含 `[motion-check]` 的临时代码**，并确认最终源码 diff 中无残留。
7. **隔离配置 `config.json` 的精确写法（与基线测量完全一致）**
   - 本方案 §5 的固定像素框 `B=(620,1280,200,212)` 基线实测时使用的 `homeLayout` 是下面这组 3 项布局（首页卡片行 `homeCards=3`，`firstCardRect` 实测为 `x=216.25, width=712.5`）。写入独立临时 `ud/config.json` 时必须使用同一组 `homeLayout` 才能复现该采样框：
     ```json
     {
       "glass": true,
       "glow": false,
       "fullscreen": true,
       "wallpaper": "D:\\mate-tv-desktop\\mate-tv-desktoprst\\build\\evals\\anim_blur_probe_wallpaper.png",
       "homeLayout": [
         {"id": "music", "type": "music", "span": 2},
         {"id": "video", "type": "folder", "span": 1, "title": "影视", "zone": "video", "cols": 3},
         {"id": "folder", "type": "folder", "span": 1, "title": "常用", "zone": "folder", "cols": 3}
       ]
     }
     ```
   - 每张图在 `.png.json` 解出的 DOM 快照里必须断言：`inner == [1920, 1080]`、`settings.glass is True`、`settings.glow is False`、`homeCards == 3`。`glow:false` 用于关闭指针光斑（`#cursor-glow`），消除鼠标位置不同导致的像素噪声（注意改前基线 `53.59/6.03` 是在 `glow` 默认开启下测的，但采样带 `B` 和 `S` 均远离光标初始位置，二者接近）。若断言失败，先打印布局诊断并停止，不要在未知布局上硬套像素框。

---

## 4. 通用批次流程（每个批次都按这 7 步走）

1. **批前基线与快照**
   - 确认 `python -B` 可用、无残留 `MateTV` 测试进程。
   - 运行 `python -B evals/verify.py`（会写入 `build/evals/baseline.png` 等仓库评测产物，属评测自身行为；不要改 `evals/` 输入文件），记录 6 项各自的 PASS/FAIL 和测量值。
   - 把本批要改的源文件复制到 `%TEMP%\mate_motion_batch<N>_<ts>\before\`。
2. **跑负向对照（Negative Control，必做）**
   - 用**尚未修改**的代码运行本批次的自定义像素验收脚本，确认它**失败**并记录失败测量值与截图路径。如果负向对照没失败，说明测试本身恒真或测错区域，**停止实施代码**，先修正测量脚本。
3. **实施最小代码改动**
   - 只用增量 Edit 修改目标选择器/函数。增量 diff（相对 `before` 快照，新增+删除行数）`< 80`。禁止改 `evals/`、无关 CSS 段或无关 JS 函数。
4. **同步到 `bin/renderer`**
   - PowerShell：
     ```powershell
     Copy-Item renderer\css\style.css bin\renderer\css\style.css -Force
     Copy-Item renderer\js\app.js bin\renderer\js\app.js -Force  # 仅本批改过 app.js 时
     ```
   - 用 `Get-FileHash` 确认源文件与 `bin/renderer` 副本 SHA256 一致。如果某个测试后失败、代码后续还要改，每次改后都要重新同步。
5. **正样本自定义像素验收**
   - 跑本批指定的自定义指标；要求全部阈值达标，把证据 PNG（负向对照帧、正向中途帧、正向稳定帧）保留到 `build/evals/anim_b<N>_<用途>.png`。
6. **官方回归 `verify.py` + 启动非回退（条件性 A/B）**
   - 运行 `python -B evals/verify.py`。判定规则：本批通过项一个都不能新增变红（与第 1 步的批前基线对比）；原本就红的 3 项记录测量值，不要求它们变绿，但如果原本绿的“对比度 / DPI / 主题闪白”中任何一项变红，则判本批失败。
   - 若本批改了动画时长或入场关键帧，额外做启动耗时 A/B 排除明显变慢：
     - 纯前端改动做 A/B 需准备两份独立构建目录（因 `ab_test.py:33-37` 以 `<dir>\MateTV.exe` 定位，且进程加载各自目录下的 `renderer/`）：把当前 `bin` 整个复制两份到 `%TEMP%\mate_ab_a\`（含本批前备份的 CSS/JS，替换其 `renderer/` 对应文件）和 `%TEMP%\mate_ab_b\`（含本批后文件）。`bin` 约 38 MB，复制很快。
     - 先跑自噪声基线：`python -B evals/ab_test.py --a %TEMP%\mate_ab_a --b %TEMP%\mate_ab_a --samples 5`（`--a` 与 `--b` 指向**同一个**目录路径才触发自噪声模式，`ab_test.py:98`），读取输出的自差 `abs(delta)`。
     - 再跑对照：`python -B evals/ab_test.py --a %TEMP%\mate_ab_a --b %TEMP%\mate_ab_b --samples 5`。
     - 判定：若 `|delta| > max(自噪声基线, 默认门槛 90ms)` 且 B 比 A 慢，判启动回退，本批失败；若落在噪声内（输出“不可判定”或 B 更快），记为“无超出噪声的启动回退（附 median 与 IQR）”。注意 `ab_test.py` 每次新建临时 userdata（`ab_test.py:42`），冷缓存会造成大组内极差，`ab_test.py:111` 会打印极差警告，解读时如实附上。
7. **批次收尾与失败回滚边界**
   - 全部通过后，把批前 `before` 快照保留到临时目录直到**整个方案结束**再清理。
   - 若本批第 5 或第 6 步失败：把 `%TEMP%\...\before\` 中本批改过的文件复制回 `renderer/` 并重新复制到 `bin/renderer/`；重跑该批自定义测试确认回到批前状态、`verify.py` 无新增红项；写清楚失败测量值后停止，不再做后面的批次。禁止用 `git checkout` 回滚（会连带毁掉工作区里已有的天气卡未提交改动）。
   - 批次之间不要提交 git。全部做完后保持未提交状态交给用户验收。

---

## 5. 批次 1（P0，必做，纯 CSS）：解耦遮罩淡入与玻璃模糊，消除弹层打开中途失焦/透底

- **目标文件**：`renderer/css/style.css`（唯一源码改动文件；改完复制到 `bin/renderer/css/style.css`）
- **标准动效名**：Scrim Pseudo-element Separation、Compositor-only Transform Entrance（`transform` 弹簧入场）、Backdrop Root Isolation。
- **根因（已源码与实测双重核实）**
  - `#drawer, #settings`（约 `style.css:550-558`）和 `#search-pop`（约 `style.css:599-605`）本身带有 `background: rgba(5,5,12,.35)` 遮罩底色。
  - `style.css:1361` 给 `#drawer:not([hidden]), #settings:not([hidden]), #search-pop:not([hidden])` 外层容器加了 `animation: overlay-in .22s var(--ease-out)`，而 `@keyframes overlay-in { from { opacity: 0; } }`（`style.css:1362`）让**外层容器**在 220ms 内 `opacity < 1`。
  - 结果：容器内玻璃子面板（`#drawer-panel`、`#settings-panel`、`#search-panel`，毛玻璃选择器见 `style.css:1146`）在动画期间被包进半透明 backdrop root，背景模糊失效。稳定后 `opacity=1` 才恢复模糊。
  - 实测数据（条纹探针壁纸 `build/evals/anim_blur_probe_wallpaper.png`）：
    - 采样带 `B = (x0=620, x1=1280, y0=200, y1=212)`（搜索面板内部无文字间隙）：
      - 未打开（closed）：亮度均值 `128.66`、总体标准差 `97.96`（壁纸本身竖条纹对比大）；
      - 打开中途（`progress_scrim=0.4928`）：亮度均值 `168.27`、标准差 **`53.59`**（模糊丢失，条纹透出）；
      - 打开稳定后（settled）：亮度均值 `212.05`、标准差 **`6.03`**（模糊正常抹平条纹）。
    - 上方遮罩采样带 `S = (x0=600, x1=900, y0=25, y1=50)` 亮度均值：closed `129.24` → 中途 `107.99` → settled `86.11`（暗纱正常压暗背景，压暗量 `43.13`）。

### 5.1 代码改动规格（预计增量 diff 约 25–35 行，上限 80）

1. 在 `#drawer, #settings` 规则（约 `style.css:550-558`）和 `#search-pop` 规则（约 `style.css:599-605`）中，去掉/移除 `background: rgba(5,5,12,.35)`（如果合并规则不方便拆，只删共同规则里的 background，并单独给不需要遮罩的选择器补回原背景——**先读代码确认这两条规则覆盖了哪些元素再删**，确保没有别的弹层共用这两条规则却丢掉原有背景）。
2. 新增共享的 `::before` 暗纱伪元素规则（可放在 `@keyframes overlay-in` 附近或弹层规则下方）：
   ```css
   #drawer::before, #settings::before, #search-pop::before {
     content: ''; position: absolute; inset: 0; z-index: -1;
     background: rgba(5,5,12,.35); pointer-events: none;
     animation: overlay-in .22s var(--ease-out);
   }
   ```
   - **为什么用 `z-index: -1` 是安全的**：`#drawer`、`#settings`、`#search-pop` 自身都是带定位与正 `z-index`（分别为 `10`、`12`、`13`，见 `style.css:552,555,600`）的层叠上下文根。负 `z-index` 的伪元素会画在宿主背景（现在已透明）之上、内部正常文档流玻璃子面板之下，**不会**跑到壁纸后面去。
   - `pointer-events: none` 让鼠标事件直接落到宿主容器上。原有点击外部关闭监听使用 `if (e.target.id === 'drawer') ...` 或 `e.target === el` 形式（执行前 Grep 核对 `addEventListener` 中 `drawer`/`settings`/`search-pop` 的外部关闭判断），伪元素接收不到指针事件时点击目标就是宿主元素本身，`e.target.id` 仍然是 `'search-pop'`，因此关闭逻辑不变——**但仍必须用下面的真实鼠标点击外部暗纱测试实测确认**。
3. 删除外层容器上的入场动画：把 `style.css:1361` 的
   `#drawer:not([hidden]), #settings:not([hidden]), #search-pop:not([hidden]) { animation: overlay-in .22s var(--ease-out); }`
   整条删除（外层不再做 opacity 动画；保留 `@keyframes overlay-in` 给 `::before` 复用，减少改动行数）。
4. 保留面板自身的 `dialog-up` / `dialog-pop`（`style.css:1364-1367`）。**核对这两个 `@keyframes` 只能有 `transform`**，禁止往里加 `opacity`（它们当前就是 `from { transform: ... } to { transform: none; }`，无需改动）。
5. 修改 `@media (prefers-reduced-motion: reduce)` 块（约 `style.css:1473-1483`）：原列表里包含 `#drawer:not([hidden]), #settings:not([hidden]), #search-pop:not([hidden]), ... { animation: none !important; }`。外层动画已删除后，把这三个外层选择器改为 `#drawer::before, #settings::before, #search-pop::before`（其余面板选择器保持不变）。这样减弱动态时 `animation: none !important` 作用在伪元素上，暗纱直接以默认 `opacity: 1` 显示（即 `rgba(5,5,12,.35)` 静态暗纱依然可见，不会消失），玻璃面板静态显示。

### 5.2 验收指标（全部为方案自定义工程指标，不是 `evals/` 阈值）

测试前提：
- 隔离 `ud/config.json` 写 §3.7 的精确 JSON（`glass:true`、`glow:false`、条纹壁纸绝对路径、那组 3 项 `homeLayout`）。
- 环境：`V.App(env_extra={"SMOKE_KEEP_GLASS": "1"}, userdata=<临时ud>, shots="<单帧路径>@2200", smoke=True, timeout=40)`（`V.App` 内部会自动设置 `SMOKE_TEST=1` 和 `SMOKE_USERDATA`，见 `evals/verify.py:193-199`）。
- 每次只抓 1 帧，文件名每次唯一（或每次运行前删除目标 `.png` / `.json`）。
- 每张图先校验 `.png.json` 解出的 `inner == [1920, 1080]`、`settings.glass is True`、`settings.glow is False`、`homeCards == 3`，不满足则该次记为环境采样无效（不计入正/负样本，连续 3 次无效则报告环境不具备）。

步骤与判据：

1. **参考帧**：
   - 运行 1（未点击）在 `t = nav完成 + 2200ms` 抓 `closed.png`，记 `M0` = `S` 带亮度均值、`M_B0` = `B` 带亮度均值。期望 `M0` 在 `129 ± 8`。
   - 运行 2（打开搜索后保持）：在导航完成后、预测抓帧时刻前 900ms 用真实鼠标点击搜索按钮（`1920×1080`、`s=1.25` 下搜索按钮中心实测约 `(1498, 88)`；更稳的做法是先按公式计算或截屏核对按钮坐标：按钮在右上状态栏 `#btn-search`，点击后必须验证打开成功），在 `@2200` 抓 `open_settled.png`。记 `M1` = `S` 带均值、`std_open` = `B` 带标准差。期望 `std_open ≤ 10.0`（本方案改前实测 `6.03`），并且 `diff_ratio(closed, open_settled, B, ch_thr=25)` 的 `mean_abs ≥ 50`（证明搜索面板确实打开了，改前实测 `mean_abs = 97.96`）。
2. **中途帧采样（像素验证处在过渡中）**：
   - 先跑一次无点击校准，从 `app.blob()` 日志中用正则取 `[webview] navigation completed` 行的 `[HH:MM:SS.mmm]` 时间 `T_nav` 和 `[verify] shot 0 +` 行的日志时间 `T_shot_log`，算出额外固定偏差 `extra_ms = (T_shot_log - T_nav) * 1000 - 2200`（一般为几毫秒到几十毫秒）。
   - 正式采样时：用 `app.blob()` 轮询（间隔 10ms）等到 `[webview] navigation completed` 日志行出现，从该行的日志时间戳算出预计抓帧定时器触发时刻 `T_fire_est = t_nav_wall + (2200 + extra_ms)/1000`。计划在 `T_fire_est - lead_ms/1000` 时刻执行 Win32 点击 `#btn-search`（初始 `lead_ms = 90`）。
   - 抓完一张 `mid_k.png` 后，计算 `progress_scrim = (M0 - M_scrim_k) / (M0 - M1)`。
     - 仅接受 `0.20 ≤ progress_scrim ≤ 0.85` 的样本（这是用像素证明“抓帧确实落在开启动画中间段”）。
     - 若不在窗口内，按闭环修正下一次 `lead_ms += int((progress_scrim - 0.52) * 400)`（`progress_scrim` 偏高说明抓晚了，增大 `lead` 让点击提前；偏低则减小 `lead`），最多尝试 8 次，收集 **3 个有效中途样本**。若 8 次仍收不齐 3 个，如实报告“CapturePreview 时序未能采集到足够中途样本”并附已采到的 `progress_scrim` 序列，**不要拿不在窗口内的样本充数**。
   - **改前负向对照预期**：有效中途样本的 `B` 带亮度标准差接近改前实测 `53.59`（例如 `40–65`），远大于阈值，判失败。
   - **改后通过阈值**：
     - 3 个有效中途样本的 `B` 带亮度标准差**中位数 `≤ 12.0`**，且**每一个样本 `≤ 20.0`**；
     - 每个中途样本与 `open_settled.png` 在 `B` 带上的 `mean_abs` 差 **`≤ 15.0`**（玻璃材质本身全程稳定，没有先透底再突然变糊）。
3. **遮罩压暗与外部点击关闭仍生效**：
   - 稳定打开态的 `M0 - M1`（`S` 带压暗差）必须 `≥ 25.0`（实测参考 `43.13`），证明 `z-index:-1` 的 `::before` 暗纱真实可见、没有被藏到壁纸后。
   - 外部点击关闭逻辑已在源码确认：`app.js:2124` 为 `$('#search-pop').addEventListener('click', (e) => { if (e.target.id === 'search-pop') closeSearch(); })`（抽屉与设置对应 `app.js:1915`、`app.js:2505`，判断方式完全相同）。因为 `::before` 设了 `pointer-events: none`，点击伪元素区域时事件直接穿透到宿主容器，`e.target.id` 仍是 `'search-pop'`。
   - 另外运行一次隔离实例（单槽位 `@3400`）：在导航完成后用日志对齐方式于 `t_nav + 900ms` 点击搜索按钮 `(1498, 88)` 打开搜索，于 `t_nav + 2100ms` 在外部暗纱区域 `(960, 720)` 执行一次真实鼠标点击（该点位于搜索面板底部边缘之下、搜索外部遮罩之上），于 `t_nav + 3400ms` 抓 `after_scrim_click.png`（即点击外部后约 1.3s 的稳定帧）。用 `run_single_shot(V, path, 3400, config=..., on_nav=callback)` 时把两个绝对时刻都在 `on_nav` 内按 `sleep_until_wall` 依次调度即可。
     - 判据：`diff_stats(open_settled.png, after_scrim_click.png, B, ch_thr=25)` 的 `diff_ratio ≤ 0.05`，且 `|M_B_after_close - M_B0| ≤ 6.0`。即点击外部遮罩确实关闭了搜索面板，且面板区域恢复关闭前画面。
4. **抽屉与设置的稳定态抽查 + 伪元素不挡内部按钮验证**（避免只修好了搜索，抽屉/设置漏改或 `z-index:-1` 层级弄错）：
   - 打开入口（源码已核实）：
     - 抽屉：`openDrawer` 的常用入口是底部 Dock 末尾的“全部应用”按钮 `.dock-all`（`app.js:1761-1766`）。
     - 设置：右上角 `#btn-control`（约 `(1698, 88)`）打开控制中心后，点击面板内按钮 `#cc-app-settings`（`app.js:2709` 绑定 `openSettings()`）。
   - 由于这两个按钮屏幕像素坐标随 Dock 排布变化，**定位技巧（无需改正式逻辑）**：按 §3.6 临时在页面加一行 `console.log('[motion-check] rects=' + JSON.stringify({dockAll: document.querySelector('.dock-all')?.getBoundingClientRect(), ccSet: document.getElementById('cc-app-settings')?.getBoundingClientRect()}))`，从 `app.blob()` 的 `[js:info] [motion-check] rects=` 行读出精确 `x/y/width/height`，乘 1（`getBoundingClientRect()` 已是视口 CSS px，且 `dpr=1`、窗口左上在 `(0,0)` 时屏幕坐标即视口坐标；若窗口不在 `(0,0)` 用 Win32 `GetWindowRect` 加上窗口左上偏移），然后**删掉这行临时日志**再跑下面的正式测试。
   - 抽屉：点击 `.dock-all` 中心 -> 等 1s 抓 `build/evals/anim_b1_drawer_open.png` -> 再点击抽屉内部任意一个正常可见的应用格子/按钮确认能响应（例如不关闭抽屉地点击一个会进入二级或关闭抽屉的项目，通过前后 PNG 差异 `diff_ratio > 0.05` 证明内部按钮没有被透明层挡住）。
   - 设置：点击 `(1698, 88)` 打开控制中心 -> 点击 `#cc-app-settings` 中心 -> 等 1s 抓 `build/evals/anim_b1_settings_open.png`（注意若此时 `openSettings()` 内部未立即关闭控制中心，两者重叠属原代码行为，只看设置面板是否正常显示）。
   - 确认上述两张 PNG 中面板正常显示、外部暗纱变暗、玻璃模糊无条纹透底；文件路径写入报告并说明已打开查看。

---

## 6. 批次 2（P1，必做，CSS + 单组件 JS）：控制中心可打断 transform 退场与状态机竞态保护

- **目标文件**：`renderer/js/app.js`、`renderer/css/style.css`（改完复制到 `bin/renderer/js/app.js` 与 `bin/renderer/css/style.css`）
- **标准动效名**：Dematerialization 的 transform 近似（Transform-only Exit）、Interruptible Animation with WAAPI（可打断动画）、State Token / Monotonic Sequence Guard（单调序号防异步竞态）。
- **为什么只先做 `#control-pop`**：
  - 它打开时有弹性入场 `#control-pop:not([hidden]) { animation: pop-top .3s var(--ease-spring); transform-origin: top right; }`（`style.css:1368`，`pop-top` 为 `translateY(-12px) scale(.96) -> none`，纯 transform，`style.css:1377`），关闭却直接 `hidden = true`（`app.js:2690-2694`）。
  - 它没有外层遮罩 div（不像抽屉/搜索），若在自身做 `opacity` 淡出会立即触发 backdrop root 丢模糊（见 §2.2 第 1 条）。因此**只允许做 transform 退场**。
  - 一次只做这一个面板，diff 容易控制在 `< 80` 行，状态机和点击测试能彻底跑透；验证通过后若要扩展到其他弹层，留给用户后续另行批准的小批次，不在本批顺手扩展。

### 6.1 现有调用点与两个必避代码陷阱（已逐行核对 `app.js`）

`closeControl` 在 `app.js` 中的全部出现位置：
- `app.js:189`：打开右键菜单 `ctxMenu` 时互斥关闭（`if (!opts.keepPanels) { closeControl(); closeMenuOnlyOthers(); }`）——应传立即关闭。
- `app.js:2101`：`openSearch()` 内互斥关闭（`closeDrawer(); closeSettings(); closeControl();`）——应传立即关闭，避免关闭中的控制中心（`z-index: 14`，高于搜索弹层 `z-index: 13`）在新打开搜索上方残影叠加 160ms。
- `app.js:2695`：点击右上角按钮切换 `$('#btn-control')`：`$('#control-pop').hidden ? openControl() : closeControl();`——用户主动开关，走动画。
- `app.js:2696`：点击面板内关闭按钮 `$('#control-close').addEventListener('click', closeControl)`——用户主动关闭，走动画。
- `app.js:2709`：点击 `#cc-app-settings`（`closeControl(); openSettings();`）——切换到设置面板，应传立即关闭，避免两个玻璃弹层同屏交叠。
- `app.js:2714`：点击外部空白 `pointerdown` 监听 `if (!e.target.closest('#control-pop, #btn-control')) closeControl();`——用户主动取消，走动画。
- `app.js:2748`：Esc 键 `closeDrawer(); closeSettings(); closeControl(); closeSearch();`（在 `closeAllPanels` 相关监听里，先读 `2740-2755` 确认上下文）——建议传立即关闭保持 Esc 干脆。

**陷阱 1：事件对象当参数传**
- `$('#control-close').addEventListener('click', closeControl)` 会自动把 `MouseEvent` 作为第一个实参传给 `closeControl`。
- 如果写成 `function closeControl(immediate = false) { if (immediate) ... }`，点击关闭按钮时 `immediate` 收到 `MouseEvent`（truthy），就会**静默走成立即关闭、永远不播放退场动画**，测试也会假性误判！
- **规避**：新函数签名统一写成 `function closeControl(opts)`，判断条件写 `const immediate = !!(opts && opts.immediate === true);`；同时把 `app.js:2696` 改成 `$('#control-close').addEventListener('click', () => closeControl());`（消歧，多 0 行净增）。`app.js:2748` 在 `forEach` 或 `addEventListener` 回调里若有直接引用同理检查。

**陷阱 2：动画期间 `hidden` 仍为 `false`，按钮切换判断失效**
- 退出动画持续约 `160ms`，这期间面板 DOM 上 `.hidden` 仍是 `false`。如果用户在这期间点 `#btn-control`，原判断 `$('#control-pop').hidden ? openControl() : closeControl()` 会再次调用关闭而不是重开。
- **规避**：把 `app.js:2695` 改为显式状态判断：`$('#btn-control').addEventListener('click', () => { const p = $('#control-pop'); (p.hidden || p.classList.contains('is-closing')) ? openControl() : closeControl(); });`

### 6.2 代码实现规格（参考骨架，可按现状微调但逻辑不变，预计增量 diff 45–65 行）

在 `app.js` 中 `openControl` 附近维护模块级状态：

```js
let ccCloseSeq = 0;          // 单调序号：防止旧的延迟回调把重开后的面板隐藏
let ccCloseAnim = null;      // 当前 WAAPI 动画句柄：重开时 cancel 释放资源

function openControl() {
  markOpener();
  const p = $('#control-pop');
  ccCloseSeq++;              // 使任何在途退场回调失效
  if (ccCloseAnim) { try { ccCloseAnim.cancel(); } catch (e) {} ccCloseAnim = null; }
  p.classList.remove('is-closing');  // 移除该类后 :not([hidden]) 重新匹配，CSS pop-top 入场自动重播
  p.hidden = false;
  refreshQuick();
  openPanelFocus('#control-pop', '#cc-wifi');
}

function closeControl(opts) {
  const p = $('#control-pop');
  const immediate = !!(opts && opts.immediate === true);
  const reduce = !!(window.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches);
  if (p.hidden || p.classList.contains('is-closing')) {
    if (immediate && !p.hidden) { ccCloseSeq++; p.hidden = true; p.classList.remove('is-closing'); closePanelFocus(); }
    return;
  }
  if (ccCloseAnim) { try { ccCloseAnim.cancel(); } catch (e) {} ccCloseAnim = null; }
  const seq = ++ccCloseSeq;
  closePanelFocus();         // 退出开始时立即移走焦点，不把焦点留在正在消失的面板里

  if (immediate || reduce || typeof p.animate !== 'function') {
    p.hidden = true;
    p.classList.remove('is-closing');
    return;
  }

  // 防重复隐藏 + 立即禁鼠标：退场 160ms 内用户点击穿透到面板按钮会造成误触
  p.classList.add('is-closing');
  // 关键：WAAPI easing 参数不解析 CSS var()，必须传字面量或从 computedStyle 读字符串
  const easeOut = (getComputedStyle(document.documentElement).getPropertyValue('--ease-out') || 'cubic-bezier(.2,.8,.25,1)').trim();
  const anim = p.animate(
    [{ transform: 'none' }, { transform: 'translateY(-10px) scale(.97)' }],
    { duration: 160, easing: easeOut, fill: 'none' }
  );
  ccCloseAnim = anim;
  let finished = false;
  const finish = () => {
    if (finished || seq !== ccCloseSeq) return; // 序号不匹配说明已经重开，绝不能 hidden
    finished = true;
    p.classList.remove('is-closing');
    p.hidden = true;
    ccCloseAnim = null;
  };
  anim.onfinish = finish;
  // 兜底超时：防止窗口最小化/合成器节流导致 onfinish 不触发，面板永久卡在半透明状态
  setTimeout(finish, 260);
}
```

配套 CSS（加在 `#control-pop:not([hidden])` 规则之后即可）：
```css
#control-pop.is-closing { animation: none !important; pointer-events: none; }
```
- `animation: none !important` 的作用：在面板刚打开不到 300ms 就关闭等边界情况下，屏蔽仍在运行的 CSS `pop-top` 动画。根据 Web Animations 级联规则，CSS 动画优先级高于 `element.animate()` 创建的动画，不禁掉它会导致开场早期按关闭时 WAAPI transform 被覆盖。

同步更新 `closeControl(...)` 调用点：
- `app.js:189` -> `closeControl({ immediate: true })`
- `app.js:2101` -> `closeControl({ immediate: true })`（注意同一行还有 `closeDrawer(); closeSettings();`，只改 `closeControl()` 那一段，不动其他两个函数，保持 diff 小）
- `app.js:2695` -> 改为 `(p.hidden || p.classList.contains('is-closing')) ? openControl() : closeControl()`（见上）
- `app.js:2696` -> `() => closeControl()`（或直接保留 `closeControl` 也可，因为签名用对象判断 `.immediate`，但为了可读性建议箭头函数）
- `app.js:2709` -> `closeControl({ immediate: true })`
- `app.js:2714`、`app.js:2748` 保持/改为上述规格。

如果算增量 diff（相对批前快照）接近或超过 80 行，精简 `openControl` 里 `try/catch` 行（直接 `ccCloseAnim.cancel()`，因为只持有本函数创建的 `Animation` 实例，`cancel()` 不会抛异常）以压回 80 行以内，**不要为省行数删序号守卫或 `reduce` 判断**。

### 6.3 验收指标与协议（自定义工程指标）

所有测试都在隔离配置 `{"glass": true, "glow": false, "fullscreen": true}` 下运行（默认壁纸即可，无需条纹壁纸，因为本批测的是开合运动而非模糊半径；在 `glow:false` 且无图标提取时，静态桌面两次抓帧在控制中心区域应几乎一致）。

1. **参考帧与自动面板包围盒**
   - 抓未打开控制中心的 `cc_closed.png`（记为 `C`）。
   - 真实鼠标点击右上角控制中心按钮（实测约 `(1698, 88)`，`inner=[1920,1080]` 下 `#btn-control`；点击后确认 `#control-pop` 打开），等待 `900ms` 后抓 `cc_open.png`（记为 `O`）。
   - 由脚本计算 `C` 与 `O` 的差异像素包围盒 `R_box`：扫描右半屏 `x ∈ [1200, 1900], y ∈ [100, 900]`，找出任一通道绝对差 `> 30` 的像素 `x/y` 极值，向外扩 4px 作为 `R_box`，并在报告中记录 `R_box`（预期宽度约 `500–560px`）。后面所有指标都在 `R_box` 内用附录 A `diff_stats(read_png, ..., R_box, ch_thr=25)` 计算：
     - `dC` = 样本与 `C` 的 `diff_ratio`（面板可见程度：关干净接近 `0`，开稳接近 `0.5–1.0`，用实测 `O` vs `C` 的 `dC_open` 做基准）；
     - `dO` = 样本与 `O` 的 `diff_ratio`（面板相对稳定打开态的位置/形变差异）。

2. **负向对照（改前代码跑）**
   - 每轮独立进程、单槽位抓帧：打开控制中心并稳定后（约 `nav_done + 1100ms`），在 `nav_done + 1200ms` 真实鼠标点击 `(1698, 88)` 关闭，抓帧槽位设在 `nav_done + 1200ms + 55ms = @1255`（目标在点击后约 55ms 抓帧）。记录日志里 `[verify] shot 0` 时间与 Python 记录的发送关闭点击的系统时间差 `dt_close_ms`。
   - 改前代码是立即 `hidden = true`，抓到的帧面板已经消失，`dC ≤ 0.02`（即使抓帧比点击早了几十毫秒导致面板还在打开态，也会 `dO ≤ 0.03`，见下文的联合判据——两种错位都会被联合判据拒绝）。
   - 跑 **5 次**单帧采样，记录满足“联合退场中判据”（见下）的样本数。预期改前为 **0/5**（如果不是 0/5，检查点击坐标与时机）。

3. **改后退场动画验收**
   - 通过判据（联合谓词）：一帧样本必须**同时满足**
     - `dC ≥ 0.20 * dC_open`（面板仍清晰可见，未瞬间消失）；
     - `dO ≥ 0.02`（面板位置/缩放相对完全打开态发生了可测位移，而不是静止停在原位的打开帧）。
     - 解释：`0.20 * dC_open` 用相对比例而非死数字，适应不同壁纸下玻璃底差异。若 `dC_open < 0.25`（玻璃面板和壁纸颜色太接近导致整框像素变化比例偏小），改用 `dC ≥ 0.35` 固定下限并在报告注明——实测先跑改前参考值再定，写入报告。为免执行 AI 歧义，固定主判据直接用绝对双条件：`dC ≥ 0.18` 且 `dO ≥ 0.015`（在 `glow:false` 的 L2 `.70` 奶白底面板下，面板盖住大部分壁纸，`dC` 在稳定打开态通常 > 0.35；先跑改前 `C`/`O` 算出 `dC_open`，若 `dC_open < 0.30` 则把比例 `max(0.10, 0.2*dC_open)` 记为阈值并写入报告）。
   - 阈值：5 次采样中至少 **3 次**满足上述联合谓词；且这几次样本的 `dt_close_ms` 分布和 `dC`、`dO` 全部列表写进报告。中途样本 PNG 存为 `build/evals/anim_b2_cc_closing_mid.png`，稳定关闭后的帧存为 `build/evals/anim_b2_cc_closed_after.png`。

4. **关闭完成彻底隐藏**
   - 独立运行：打开并稳定 -> 点击关闭 -> 点击后 `900ms` 抓 `cc_closed_after.png`（延迟足够超过 `160ms` 退场 + `260ms` 兜底）。
   - 判据：`dC ≤ 0.02`（与从未打开的 `C` 差异像素比例 ≤2%，排除时钟秒/分跳变——采样框在右侧控制中心，不与左侧时钟重叠）。证明延迟 `hidden = true` 确实执行、无残留透明玻璃盖住桌面。

5. **重开竞态测试（本批核心可靠性指标）**
   - 独立运行（`@3400` 单槽位抓帧）：
     - `nav_done + 900ms` 点击 `(1698, 88)` 打开控制中心；
     - `nav_done + 2000ms` 再次点击 `(1698, 88)` 触发关闭；
     - `nav_done + 2065ms`（关闭开始后约 `65ms`、160ms 退场尚未结束时）第三次点击 `(1698, 88)` 触发重开；
     - `nav_done + 3400ms`（距重开约 `1335ms`，所有动画与兜底定时器均已结束）抓 `cc_reopen_race.png`。
   - 判据：与稳定打开参考 `O` 比较，`dO ≤ 0.03`（面板完整重开且处于打开静止态，没有被迟到的 `setTimeout`/旧 `onfinish` 误设为 `hidden` 或卡在 `.is-closing`）。随后再点击一次 `(1698, 88)` 关闭、`800ms` 后另行单槽位抓帧（或另一个独立进程重复序列），确认仍能正常关闭到 `dC ≤ 0.02`（证明 `is-closing` 类和 `pointer-events:none` 没有残留死锁）。将 `cc_reopen_race.png` 存入 `build/evals/anim_b2_cc_reopen_race.png`。

6. **互斥切换不走退场动画（防两弹层叠影）**
   - 独立运行：打开控制中心并稳定（`nav_done + 1000ms`）-> 点击右上角搜索按钮 `(1498, 88)` 触发 `openSearch()`（内部 `app.js:2101` 调 `closeControl({ immediate: true })`）-> 在点击搜索后 `60ms` 抓帧（`nav_done + 1360ms` 单槽位）。
   - 判据：控制中心区域（`R_box` 的上半部无搜索重叠区，例如把 `R_box` 的 `y` 上限截到搜索弹层面板顶边以上，或直接用关闭态 `C` 对比控制中心右下超出搜索框的部分）控制中心已隐藏。更简单可靠的整窗指标：直接对 `R_box` 内 `dC` 计算时，用同一测试跑改前代码（互斥也是立即关闭）作基准，要求改后与改前互斥帧的 `diff_ratio` `≤ 0.05`（两者都已即时关闭，而后续打开搜索本身的中间态帧差异允许存在；或将采样放在点击搜索后 `500ms` 的稳定态 `@1700`，要求与改前“点搜索后 500ms 稳定帧”在 `R_box` 内的 `diff_ratio ≤ 0.03`——验证切换完成后没有控制中心残留）。推荐后者（`500ms` 稳定态对比），无中途时间窗敏感性。

7. **`prefers-reduced-motion` 分支验证**
   - 用 `env_extra` 增加 `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS="--force-prefers-reduced-motion"` 启动隔离实例（其余 `SMOKE_KEEP_GLASS=1` 不变）。
   - **守卫**：检查 `app.blob()` 中 `[env] browserArgs=` 日志行（`webview_host.cpp:512` 输出）是否包含 `force-prefers-reduced-motion`。若包含，执行“打开并稳定 -> 点击关闭 -> 点击后 `90ms` 单槽位抓帧”，判据：`dC ≤ 0.02`（立即关闭无退场）。
   - 同时可用 §3.6 的临时 `[motion-check]` `console.log` 打印一次 `matchMedia('(prefers-reduced-motion: reduce)').matches` 为 `true` 作直接证据（测完删除临时代码）。
   - 若宿主未透传该环境变量（`[env] browserArgs=` 中不含它），在报告中明确写 **“reduced-motion 未做真机运行时实测：宿主 browserArgs 未透传 `--force-prefers-reduced-motion`；代码分支已审查”**，禁止写成“已通过”。

---

## 7. 批次 3（P2，可选）：CSS `linear()` 物理弹簧缓动限定到 transform 通道

- **前置条件**：批次 1、2 均已完成并通过各自验收，`verify.py` 无新增红项。若前序任一失败或用户只要求做 P0/P1，直接跳过本批。
- **目标文件**：`renderer/css/style.css`（预计增量 diff 10–30 行）
- **问题（源码事实）**：
  - `:root` 定义 `--ease-spring: cubic-bezier(.34, 1.32, .44, 1)`（`style.css:72`）。`cubic-bezier` 第二个 y 控制点 `1.32 > 1`，天然带约 `10%` 左右的过冲。
  - `style.css:1384-1389` 把一批小控件（如 `.mini-btn`、`.dock-item`、`.status-btn` 等，**写代码前先 Read `style.css:1378-1396` 确认精确选择器和原 `transition` 写法**）的过渡曲线设为 `var(--ease-spring)`，其中存在 `transition: all .18s ...`。
  - `transition: all` + 过冲曲线：除 `transform` 外，`background-color` / `border-color` / `box-shadow` 等也按 `1.32` 过冲曲线插值（颜色通道虽被裁剪，但会在接近终点时产生非单调饱和/回跳）。
- **改法**：
  1. 在 `:root` 的 `--ease-spring` 下面新增一条**只作用于 transform 的**物理阻尼弹簧曲线 `--ease-spring-phys`。物理模型为欠阻尼二阶系统阶跃响应：
     \[
     x(t) = 1 - e^{-\zeta \omega_n t}\left(\cos(\omega_d t) + \frac{\zeta\omega_n}{\omega_d}\sin(\omega_d t)\right),\quad \omega_d = \omega_n\sqrt{1-\zeta^2}
     \]
     取 `ζ = 0.58`（理论超调量 `exp(-πζ/√(1-ζ²)) ≈ 10.68%`）、`ωn = 26 rad/s`、总时长 `340ms`，按 32 个均匀时间点采样并强制首值 `0`、末值 `1`，写成**等距 `linear()` 简写**（省略位置百分比，规范默认从 `0%` 到 `100%` 均匀分布，字符串仅约 230 字符，无顺序歧义）。附录 A 的 `spring_linear()` 已实测输出 `min=0.0000`、`max=1.1068`。
     用下面这组精确参数调用附录 A 的 `spring_linear()`（ζ=0.58、ωn=26 rad/s、时长 340ms、32 个间隔共 33 点），输出字符串直接粘贴到 `:root`：
     ```css
     --ease-spring-phys: linear(0, 0.03417, 0.12164, 0.24212, 0.37873, 0.5182, 0.65069, 0.76952, 0.87072, 0.95256, 1.01504, 1.05941, 1.08777, 1.10265, 1.10679, 1.10287, 1.09335, 1.08039, 1.06576, 1.05087, 1.03677, 1.02415, 1.01342, 1.00476, 0.99817, 0.9935, 0.99054, 0.989, 0.9886, 0.98904, 0.99008, 0.99147, 1);
     ```
     上面这串已经由 `spring_linear()` 实际生成并核对：共 33 个数值（首 `0`、末 `1`），峰值出现在第 14 个点 `1.10679`（对应理论超调 `max = 1.1068`）。执行时也可运行 `spring_linear()` 对照输出一致性。
  2. 对第 `1378–1396` 行中原本使用 `var(--ease-spring)` 且带 `transition: all` 的选择器（只改其中 1–2 个小型按钮选择器即可，范围最小化，优先 `.mini-btn` 或 `.status-btn`），把 `transition: all ...` 展开为显式属性列表：
     - `transform .34s var(--ease-spring-phys)`；
     - 其余原本会变化的非 transform 属性（如 `background-color`、`border-color`、`box-shadow` 或 `color`）显式列出并使用 `--ease-out`（如 `background-color .18s var(--ease-out), border-color .18s var(--ease-out)`）。
     - **禁止**把 `--ease-spring-phys` 赋给 `transition: all`，**禁止**改动 `@keyframes` 里玻璃面板的入场曲线（玻璃面板入场已由批次 1 保持 transform-only，本批不再扩大面）。
  3. 验证前先用 §3.6 的临时 `console.log('[motion-check] cssLinear=' + CSS.supports('transition-timing-function', 'linear(0, 0.5, 1)'))` 跑一次确认日志输出 `true`（预期 Chromium 159 为 `true`），测完删除。

- **验收指标**：
  1. **静止态零残留（最硬指标）**：`glass` 开、`glow:false` 下，未悬停时抓静止截图 `S_rest_after`，与改动前同配置静止截图 `S_rest_before` 比较：在鼠标未碰到的状态栏区域上，`scripts/png_diff.py` 或直接 `diff_stats` 的 `diff_ratio ≤ 0.01`（容差考虑图标异步加载，测试必须等到日志出现 `[boot-render] full` 图标就绪信号后再等 500ms 抓帧，遵循 `PROBE.md:92` 的图标竞态规避规则）。
  2. **过渡生效且能回到精确终态**：对改过的小按钮，用真实鼠标按下->松开（点击或悬停）触发 `transform` 过渡，在松开后约 `80ms` 抓一张过渡中帧 `S_mid`，在松开后 `900ms` 抓一张静止帧 `S_end`：
     - 按钮局部小框（包围按钮本身，尺寸约 `80×80`）内 `S_mid` vs `S_end` 的 `diff_ratio ≥ 0.01`（证明新曲线确实在过渡而不影响 transform 动画执行）；
     - `S_end` vs 改动前同位置静止帧的 `diff_ratio ≤ 0.03`（曲线末值为 `1`，精确回到无 transform 的终态，无残留位移）。
  3. **启动非回退**：按 §4 第 6 步跑 `evals/ab_test.py`（自噪声基线 + A/B 各 5 样本），报告 median、IQR 与 delta，要求未出现超出噪声门槛的启动变慢。
  4. **如实口径**：本批的收益本质是“消除颜色属性被过冲曲线插值的非单调性，并给 transform 提供物理阻尼曲线”。汇报只写：`CSS.supports` 结果、采样曲线超调峰值（数学值 `1.1068`）、静止态像素差比例、过渡帧差比例、`verify.py` 结果。**禁止**把像素差小直接说成“肉眼体验更好”。

---

## 附录 A：纯 Python 测量辅助脚本（零第三方依赖，直接保存使用）

使用方式：把下面代码块原样保存为 `%TEMP%\mate_motion_probe\mprobe.py`。运行时统一加 `-B`，例如 `python -B %TEMP%\mate_motion_probe\mprobe.py --selftest`。代码内已设置 `sys.dont_write_bytecode = True`，不会往 `scripts/` 或 `evals/` 写 `__pycache__`。

脚本核心已在本次方案编写过程中对真实证据 PNG 验证通过，在基线帧上输出：
- `B` 带标准差：closed `97.96` / mid `53.59` / settled `6.03`；`B` 带均值 `128.66` / `168.27` / `212.05`；
- `S` 带亮度均值：closed `129.24` / mid `107.99` / settled `86.11`；`progress_scrim(mid) = 0.4928`；
- 弹簧 `spring_linear()`：33 个点，`min=0.0000`，`max=1.1068`。

```python
import ctypes
import importlib.util
import json
import math
import os
import re
import shutil
import statistics
import sys
import tempfile
import time

sys.dont_write_bytecode = True

REPO = r"D:\mate-tv-desktop\mate-tv-desktoprst"
U32 = ctypes.windll.user32 if os.name == "nt" else None


def load_png_reader(repo=REPO):
    """只读复用 scripts/png_diff.py 的纯 stdlib PNG 解码器，不改动仓库文件。"""
    path = os.path.join(repo, "scripts", "png_diff.py")
    spec = importlib.util.spec_from_file_location("mate_png_diff", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.read_png


def load_verify(repo=REPO):
    """加载 evals/verify.py 以复用隔离 App 启动器、日志读取与退出逻辑（只读）。"""
    if repo not in sys.path:
        sys.path.insert(0, repo)
    sys.dont_write_bytecode = True
    from evals import verify as V
    return V


def load_dom(png_path):
    with open(png_path + ".json", "r", encoding="utf-8") as f:
        raw = json.load(f)
    return json.loads(raw) if isinstance(raw, str) else raw


def stats_band(read_png, png_path, box):
    """box=(x0,x1,y0,y1) 半开区间，返回 (Rec.709 亮度均值, 亮度总体标准差)。"""
    x0, x1, y0, y1 = box
    w, h, ch, px = read_png(png_path)
    vals = []
    for y in range(y0, y1):
        base = y * w * ch
        for x in range(x0, x1):
            i = base + x * ch
            vals.append(0.2126 * px[i] + 0.7152 * px[i + 1] + 0.0722 * px[i + 2])
    return sum(vals) / len(vals), statistics.pstdev(vals)


def diff_stats(read_png, a_path, b_path, box, ch_thr=25):
    """返回 (最大通道差>ch_thr 的像素比例, 平均绝对 RGB 差)。"""
    x0, x1, y0, y1 = box
    w1, h1, c1, pa = read_png(a_path)
    w2, h2, c2, pb = read_png(b_path)
    if (w1, h1) != (w2, h2):
        raise RuntimeError("PNG size mismatch: %sx%s vs %sx%s" % (w1, h1, w2, h2))
    n = diff_px = 0
    s_abs = 0.0
    for y in range(y0, y1):
        row_a = y * w1 * c1
        row_b = y * w2 * c2
        for x in range(x0, x1):
            j = row_a + x * c1
            k = row_b + x * c2
            d0 = abs(pa[j] - pb[k])
            d1 = abs(pa[j + 1] - pb[k + 1])
            d2 = abs(pa[j + 2] - pb[k + 2])
            if max(d0, d1, d2) > ch_thr:
                diff_px += 1
            s_abs += (d0 + d1 + d2) / 3.0
            n += 1
    return diff_px / n, s_abs / n


def log_wall_seconds(blob, pattern):
    """从 app.blob() 中按正则 pattern（不带 [时间] 前缀）取第一条匹配日志的当日秒数时间。"""
    m = re.search(r"\[(\d{2}):(\d{2}):(\d{2}\.\d{3})\]\s+" + pattern, blob)
    if not m:
        return None
    return int(m.group(1)) * 3600 + int(m.group(2)) * 60 + float(m.group(3))


def spring_linear(zeta=0.58, omega=26.0, duration_ms=340.0, steps=32):
    wd = omega * math.sqrt(1.0 - zeta * zeta)
    vals = []
    for k in range(steps + 1):
        t = (k / steps) * (duration_ms / 1000.0)
        v = 1.0 - math.exp(-zeta * omega * t) * (
            math.cos(wd * t) + (zeta * omega / wd) * math.sin(wd * t)
        )
        vals.append(v)
    vals[0], vals[-1] = 0.0, 1.0
    nums = [("%.5f" % v).rstrip("0").rstrip(".") for v in vals]
    nums[0], nums[-1] = "0", "1"
    return "linear(" + ", ".join(nums) + ")", min(vals), max(vals)


# ---------------- Win32 鼠标与窗口清理 ----------------

if U32 is not None:
    U32.SetCursorPos.argtypes = [ctypes.c_int, ctypes.c_int]
    U32.mouse_event.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_void_p]
    U32.SetWindowPos.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
                                 ctypes.c_int, ctypes.c_int, ctypes.c_uint]
    U32.SetForegroundWindow.argtypes = [ctypes.c_void_p]


def click_at(x, y, hold_ms=35):
    """真实左键点击屏幕物理坐标 (x,y)。调用前确保已 foreground(hwnd)。"""
    U32.SetCursorPos(int(x), int(y))
    time.sleep(0.03)
    U32.mouse_event(0x0002, 0, 0, 0, None)  # LEFTDOWN
    time.sleep(hold_ms / 1000.0)
    U32.mouse_event(0x0004, 0, 0, 0, None)  # LEFTUP


def foreground(hwnd):
    """仅改 Z 序不改几何尺寸：临时置 TOPMOST 并前台激活，确保鼠标点击真实送达按钮。"""
    # SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE = 0x0001|0x0002|0x0010 = 0x0013
    U32.SetWindowPos(ctypes.c_void_p(hwnd), ctypes.c_void_p(-1), 0, 0, 0, 0, 0x0013)
    U32.SetForegroundWindow(ctypes.c_void_p(hwnd))
    time.sleep(0.08)


def sleep_until_wall(target_wall_sec):
    """休眠到本地当日秒 target_wall_sec（由 wall_clock_seconds / 日志时间戳同一基准得到）。"""
    dt = target_wall_sec - wall_clock_seconds(time.time())
    if dt > 0:
        time.sleep(dt)


def wall_clock_seconds(epoch_ts):
    lt = time.localtime(epoch_ts)
    return lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec + (epoch_ts - math.floor(epoch_ts))


def cleanup_app(app, V):
    """无桌面残留退出：先撤 TOPMOST，再刷新桌面，再发 WM_MT_QUIT（绝不发 WM_CLOSE）。"""
    try:
        if app and app.hwnd:
            # HWND_NOTOPMOST=-2
            U32.SetWindowPos(ctypes.c_void_p(app.hwnd), ctypes.c_void_p(-2), 0, 0, 0, 0, 0x0013)
    except Exception:
        pass
    try:
        if U32 is not None:
            # RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_UPDATENOW|RDW_FRAME|RDW_ERASE|RDW_NOCHILDREN 取保守刷新：
            # 0x0185 = RDW_INVALIDATE(0x1)|RDW_ERASE(0x4)|RDW_ALLCHILDREN(0x80)|RDW_UPDATENOW(0x100)
            U32.RedrawWindow(None, None, None, 0x0185)
    except Exception:
        pass
    if app is not None:
        try:
            app.close()  # verify.py 内部 post_quit（WM_MT_QUIT）并等 15s
        except Exception:
            pass
    try:
        U32.RedrawWindow(None, None, None, 0x0185)
    except Exception:
        pass


def run_single_shot(V, png_path, delay_ms, config=None, env_extra=None, on_nav=None,
                    wait_after_ms=600, timeout=40):
    """单槽位隔离运行并抓 1 帧：自动清理目标旧文件、写临时 ud/config.json、等待 PNG+JSON 落盘、
    通过回调 on_nav(app, t_nav_wall) 执行定时点击，最后无残留关闭。

    on_nav 内建议用：
        lead_s = ...
        sleep_until_wall(t_nav_wall + delay_ms/1000.0 - lead_ms/1000.0)
        foreground(app.hwnd); click_at(...)
    返回 (png_path, blob, dom)。blob 为本实例启动后新增的 native-host.log 内容。
    """
    for p in (png_path, png_path + ".json"):
        if os.path.exists(p):
            os.remove(p)
    ud = tempfile.mkdtemp(prefix="mate_motion_ud_")
    app = None
    try:
        if config is not None:
            os.makedirs(ud, exist_ok=True)
            with open(os.path.join(ud, "config.json"), "w", encoding="utf-8") as f:
                json.dump(config, f, ensure_ascii=False)
        env = dict(env_extra or {})
        env.setdefault("SMOKE_KEEP_GLASS", "1")
        app = V.App(env_extra=env, userdata=ud, shots="%s@%d" % (png_path, int(delay_ms)),
                    smoke=True, timeout=timeout)
        # 等 nav_done 与 navigation completed 日志出现
        deadline = time.time() + timeout
        while time.time() < deadline:
            blob = app.blob()
            t_nav = log_wall_seconds(blob, r"\[webview\] navigation completed")
            if t_nav is not None and app.hwnd:
                break
            time.sleep(0.01)
        blob = app.blob()
        t_nav = log_wall_seconds(blob, r"\[webview\] navigation completed")
        if t_nav is None:
            raise RuntimeError("未等到 [webview] navigation completed 日志")

        if on_nav is not None:
            on_nav(app, t_nav)

        # 等抓帧完成标志（capture preview hr=0）与 PNG/JSON 实际写入
        deadline = time.time() + timeout
        while time.time() < deadline:
            blob = app.blob()
            if (re.search(r"\[verify\] capture preview hr=0", blob)
                    and os.path.exists(png_path) and os.path.getsize(png_path) > 0
                    and os.path.exists(png_path + ".json") and os.path.getsize(png_path + ".json") > 0):
                # 给 DOM JSON 异步写入留一拍余量
                time.sleep(max(0.05, wait_after_ms / 1000.0))
                break
            time.sleep(0.02)
        blob = app.blob()
        if not os.path.exists(png_path):
            raise RuntimeError("抓帧未落盘: " + png_path)
        dom = load_dom(png_path)
        return png_path, blob, dom
    finally:
        cleanup_app(app, V)
        V.kill_stray()
        time.sleep(0.3)
        shutil.rmtree(ud, ignore_errors=True)


if __name__ == "__main__":
    s, mn, mx = spring_linear()
    print("spring min=%.4f max=%.4f" % (mn, mx))
    print("--ease-spring-phys: " + s + ";")
    if "--selftest" in sys.argv:
        rp = load_png_reader(REPO)
        probe_dir = os.path.join(tempfile.gettempdir(), "mate_hero_unify", "out")
        p0, p1, p3 = (os.path.join(probe_dir, "blurprobe_%s.png" % i) for i in ("0", "1", "3"))
        if all(os.path.exists(p) for p in (p0, p1, p3)):
            B = (620, 1280, 200, 212)
            S = (600, 900, 25, 50)
            for tag, p in (("closed", p0), ("mid", p1), ("settled", p3)):
                print(tag, "B(mean,std)=", tuple(round(v, 2) for v in stats_band(rp, p, B)),
                      "S_mean=", round(stats_band(rp, p, S)[0], 2))
            print("mid diff vs closed:", tuple(round(v, 4) for v in diff_stats(rp, p0, p1, B)))
        else:
            print("基线临时 PNG 不在（已被清理），跳过像素自检，公式自检已完成。")
```

---

## 附录 B：最终汇报模板（执行 AI 完成后按此格式发给用户）

```text
一、执行范围与 Git 状态
- 已完成批次：批次 1 / 批次 2（/ 批次 3 已跳过及原因）
- 未执行 git commit / push；保留原有未提交天气卡玻璃统一改动与 .miora；git status 无新增 __pycache__ 或未清理临时文件。
- 各批增量 diff（相对批前快照 git diff --no-index --numstat）：批次 1 新增 X 删 Y 共 N<80 行；批次 2 ...（附文件:行号清单）。

二、批次 1（遮罩伪元素分层 / 消除玻璃打开中途丢模糊）
- 改动位置：renderer/css/style.css:...
- 自定义像素指标（条纹探针壁纸，B=(620,1280,200,212)，progress_scrim∈[0.2,0.85] 的 3 个有效中途样本）：
  · 负向对照（改前）：B 亮度标准差中位数 XX.XX（逐次 ...），目标 ≤12 未达标（预期负向失败）
  · 改后：B 亮度标准差中位数 X.XX（逐次 ...，最大 X.XX），settled 标准差 X.XX（基线 6.03）
  · 中途 vs 稳定 B 带平均绝对差：X.XX（阈值 ≤15）
  · 遮罩压暗量 M0-M1：XX.X（阈值 ≥25，改前参考 43.13）；外部暗纱点击后关闭恢复（d_ratio=X.XXX，|ΔM|=X.XX）
- 证据截图（build/evals/）：...（列出 negative / mid / settled / drawer / settings 的完整路径，均已查看确认画面正常）

三、批次 2（#control-pop 可打断 transform 退场）
- 改动位置：renderer/js/app.js:...、renderer/css/style.css:...
- 自定义指标：联合退场中样本 X/5（阈值 ≥3），关闭后 dC=...，65ms 重开竞态 dO=...，互斥切换 500ms 稳定帧 diff=...
- reduced-motion：实测值/或明确写未实测原因（附 [env] browserArgs= 日志行）
- 证据截图：...（完整 build/evals/*.png 路径）
- 负向对照改前结果：0/5 联合样本（附测量值）

四、官方 verify.py 与启动 A/B 结果
- 批前（我自己跑的 verify.py）6 项结果 vs 收尾 6 项结果：逐项列测量值与 PASS/FAIL。
  明确写出仍红的历史项（如启动、旧 golden 像素差、RSS）及当前数值，未改 evals/、未调阈值、未重新生成 golden。
- ab_test（如执行）：自噪声基线 |delta|=X ms，对照 median A=X / B=X，delta=X ms（IQR ...），结论是否无超出噪声的启动变慢。

五、剩余未覆盖项与风险
- 例如：抽屉/设置/搜索的“关闭动画”尚未添加（本方案只要求修它们打开的失焦并给控制中心加退场，避免大范围改动）；拖拽排序 FLIP 未做；reduced-motion 若未注入成功需注明仅代码审查未实测。
```
