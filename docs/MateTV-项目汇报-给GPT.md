# MateTV Desktop（重写版）项目汇报

> 本文是给外部评审者（GPT）的完整上下文。读完后请基于本文事实给出建议，不需要假设你能看到代码。
> 如果某处信息不足，请直接指出「需要补充哪一项」，不要用通用最佳实践代替对本项目的判断。

---

## 0. 三分钟版

MateTV Desktop 是一款 Windows 桌面美化应用：把整屏当作壁纸层，在上面放一张音乐卡片（SMTC 媒体控制 + 歌词 + 封面）、时间天气、常用应用 Dock、控制中心、设置面板，窗口常驻桌面最底层，托盘 + 全局热键控制。

原版是 Electron 应用（v0.2.5，141MB 安装包 / 250MB 解包）。当前重写版是**自研 C++ 宿主 + 内嵌 QuickJS 脚本运行时 + WebView2 渲染层**，单个 exe 4.51MB，整个 `bin/` 目录 41.75MB（其中 24.3MB 是中文字体）。

已跑通的实测：冷启动到窗口可见约 1.0s（2026-12-25 网络层重做后与系统代理状态无关，3 次中位 1.02s，见 §8.6；历史同口径原版 Electron 1.94s）；MateTV.exe 自身工作集恒定 29.5MB；**整棵进程树 482–502MB**（其中 7 个 msedgewebview2 子进程占 423–444MB）；常驻 180s 内存零增长、0 异常；退出 <1s。故障恢复已做到分级处理并实测：渲染进程强杀后页面恢复（像素差 0.13–0.21%），浏览器主进程强杀后重建控件（重建约 460ms，只重建一次），恢复后音乐卡片与播放命令、设置值都能真正回到正确状态；GPU/Utility 退出只记录不重载，正常退出不触发恢复。

当前最想被外部视角检验的三件事：① 整树 490MB 内存是否可接受、有没有结构性优化空间；② 24.3MB 的字体与 41.75MB 的产物体积是否该继续压缩；③ 脚本运行时（自研 Node 兼容层）的边界划得对不对。

---

## 1. 项目定位

- 形态：Windows 10/11 桌面应用，无边框铺满屏、常驻桌面最底层（`SetWindowPos(HWND_BOTTOM, SWP_NOACTIVATE)`），任务栏可通过 AppBar 自动隐藏。
- 核心：一张音乐卡片（当前播放、封面、歌词、进度、上一首/播放/下一首），围绕它展开桌面组件。
- 次要：时间天气胶囊、应用 Dock（含文件夹/壁纸/视频分类）、控制中心（WiFi/蓝牙/护眼/深色/亮度/音量）、设置面板、搜索、组织模式（拖拽排布卡片）。
- 设计语言：HarmonyOS 风格，克制的毛玻璃（可关）、细腻描边、克制动画；文字可读性优先于透明效果。
- 质量目标：达到成熟商业桌面软件的完成度（稳定性、视觉品质、性能、可维护性），不是功能演示。

---

## 2. 为什么重写，以及已排除的方案

原版（Electron 0.2.5）的问题，也是重写的动因：
- 体积：安装包 141MB，解包后主程序 250MB，`node_modules` 含 koffi 原生模块。
- 内存与常驻成本：Electron 多进程模型在"常驻桌面"这个场景下成本偏高（本项目重写后整树仍有 490MB，主要是 WebView2，见 §8）。
- 启动：Electron 冷启动慢，桌面常驻组件对启动时延敏感。
- 原生能力要跨 FFI（koffi）：SMTC 媒体会话、任务栏 AppBar、窗口置底、托盘菜单、Shell 图标提取等都要经 FFI 绕一层，错误处理和生命周期都不好控。

已评估并否决的替代方案：
- **继续用 Electron / 换 Tauri**：仍带一个大运行时，且原生能力要么靠 FFI 要么靠插件，与"完全掌控宿主"的目标冲突。
- **引入 Rust**：收益是内存安全与生态，但当前瓶颈不在语言，在于 UI 渲染层已经是 WebView2；引入 Rust 会把团队与工具链成本翻倍，收益不明确。明确不做。
- **自研渲染引擎**：成本与风险远超收益，WebView2 已足够（系统自带、免分发、GPU 加速）。

明确的架构约束（评审时请把这些当作既定前提，除非你有强证据说明它错）：
- 不引入 Rust，不新增抽象层，不为"技术潮流"换栈。
- 保持主进程 / 渲染层 / 数据层 / 系统交互的职责边界清晰。
- 优先增量改进，不为了"看起来更现代"重写无关模块。

---

## 3. 技术栈与依赖

| 层 | 选型 | 说明 |
|---|---|---|
| 宿主 | C++20，MinGW-w64 g++ 14.2.0（ucrt, posix 线程模型） | `-static` 链接，产物无 VC 运行时依赖 |
| 脚本运行时 | QuickJS（vendored 于 `third_party/quickjs`，含 libregexp / libunicode / dtoa） | 单线程、单 context；自研 `node_compat` 兼容层 |
| 渲染 | WebView2（Evergreen Runtime，SDK vendored 于 `third_party/webview2`） | `WebView2Loader.dll` 195KB 随包分发 |
| 媒体 | 自研 `matetv-helper.exe`（2.89MB） | SMTC 会话 + 系统信息（音量/亮度/蓝牙/WiFi），JSON lines over stdio |
| 网络 | 宿主 WinHTTP（系统库），`NO_PROXY` 直连；渲染层离线（CSP `connect-src 'none'`） | 工作线程 + 回调切回 JS 线程；检查更新纯直连、失败静默返回 |
| 构建 | `scripts/build.py`（g++ 直编 + 资源准备），`scripts/prepare_js.py` 生成 `bin/js` | 项目为 git 仓库（2026-12-24 起纳入版本控制） |

第三方只有 QuickJS 与 WebView2 SDK，没有包管理器依赖，没有 npm 生态参与运行时。

---

## 4. 架构：进程与线程模型

```
MateTV.exe（单进程）
├─ UI 线程（Win32 消息循环）
│   ├─ 窗口/托盘/热键/定时器（IDT_JS_TIMER = 0x7101，驱动 JS 微任务泵）
│   ├─ WebView2 控件与 WebMessage 通道
│   ├─ ScriptRuntime（QuickJS context，仅本线程访问）
│   └─ 所有宿主对象（WindowManager / TrayManager / SystemManager / MediaManager / NativeHelper / WebViewHost）
├─ NativeHelper reader 线程（读 helper stdout，解析 JSON lines）
├─ NativeHelper watchdog 线程（100ms tick，负责重启与超时）
└─ SystemManager http 工作线程（每次请求一条，登记在册，完成即回收）

matetv-helper.exe（子进程，1 个）
├─ SMTC 会话监听（Windows.Media.Control，C++/WinRT）
└─ 系统信息采集（音量/亮度/WiFi/蓝牙）

msedgewebview2.exe（系统 WebView2 运行时，7 个进程：browser/gpu/utility/renderer×N）
```

关键设计：**非 UI 线程永不直接触碰 QuickJS**。任何来自 reader/watchdog/http 线程的结果，都经 `ScriptRuntime::postTask()` 投递到任务队列，由 UI 线程的定时器泵出。

---

## 5. 目录结构与模块职责

| 路径 | 行数 | 职责 |
|---|---|---|
| `src/main.cpp` | 123 | 组装各管理者、启动时序、退出顺序 |
| `src/host/host_app.cpp/.h` | 241 / 110 | 实现 `HostServices` 接口，把 JS 请求分派给具体管理器 |
| `src/host/host_services.h` | 106 | 纯虚接口：窗口/托盘/文件/注册表/图像/网络/媒体/助手（42 个纯虚方法） |
| `src/host/window_manager.cpp` | 182 | 无边框窗口、全屏填充、置底、显示/隐藏、热键注册、显示器信息 |
| `src/host/tray_manager.cpp` | 102 | 托盘图标、右键菜单（`TrackPopupMenu`）、Explorer 重启后重新注册 |
| `src/host/system_manager.cpp` | 501 | 文件系统、注册表、Shell（图标提取/PNG 编码）、AppBar 任务栏、WinHTTP |
| `src/host/media_manager.cpp` | 32 | 媒体命令编排（start/stop/command）与处理函数生命周期 |
| `src/host/native_helper.cpp` | 265 | helper 子进程：spawn、reader、watchdog、失败退避与放弃重启 |
| `src/host/webview_host.cpp` | 496 | WebView2 环境创建、`matetv.local` 虚拟主机映射、自定义协议分发 |
| `src/bridge/js_native_bridge.cpp` | 550 | 把 54 个宿主能力注册成全局 `__native.*`，参数解析与返回值封装 |
| `src/bridge/webview_bridge.cpp` | 302 | WebMessage 双向通道、导航生命周期、资源请求拦截（壁纸/图标） |
| `src/bridge/file_range_stream.h` | 122 | 大文件（壁纸视频）分块流式读取，供自定义协议用 |
| `src/script_runtime/js_engine.cpp/.h` | 266 / 66 | ScriptRuntime：context 生命周期、`postTask` 队列、异常上报、`readBytes` 等工具 |
| `src/script_runtime/module_loader.cpp` | 205 | CommonJS 风格 `require`（内置模块 + 文件模块 + 缓存） |
| `src/script_runtime/node_compat/*` | 8–234 | `prelude.js`(Buffer/process/console/timers) + `fs/path/https/os/crypto/electron` |
| `src/script_runtime/host_app/main_host.js` | 400 | 宿主侧业务入口：窗口事件、托盘、热键、剪贴板、设置落盘 |
| `src/common/*` | 17–84 | COM 智能指针、PNG 编码器、文件工具、协议常量 |
| `native/helper/*` | 157–430 | helper：SMTC 实现（430 行）、系统信息（255 行）、ABI 头（273 行） |
| `renderer/js/app.js` | 2433 | 渲染层主逻辑（UI、卡片、设置、控制中心、搜索、拖拽组织） |
| `renderer/js/data.js` | 274 | 数据拉取与壁纸加载（`matetv-wallpaper://`） |
| `renderer/js/focus.js` | 176 | 电视式方向键焦点管理 |
| `renderer/css/style.css` | 1340 | 全部样式（设计变量集中在顶部） |
| `bin/js/modules/*` | 27–470 | 业务模块：apps(470)/lyrics(252)/config(149)/media(124)/system(102)/update(78)/helper(42)/win32(37) |

C++ 总计约 4,480 行；宿主脚本层（`main_host.js` + `bridge.js` + 兼容层）966 行；渲染层 2,981 行 JS + 1,340 行 CSS；业务模块（`bin/js/modules`）1,281 行。

---

## 6. 关键机制

### 6.1 启动时序
1. 创建无边框窗口（`WS_POPUP` + `WS_EX_TOOLWINDOW`，不占任务栏按钮），先放到 `HWND_BOTTOM`，**不显示**。
2. 初始化 ScriptRuntime（QuickJS），装入 `prelude.js` → `node_compat` → `host_app/main_host.js`。
3. 创建 WebView2 环境（用户数据目录 `%LOCALAPPDATA%\MateTVDesktop\webview2`），注册 `matetv.local` 虚拟主机与两个自定义协议。
4. 导航到 `https://matetv.local/index.html`（本地映射，非 file://，避免 CORS/权限差异）。
5. 首次导航完成后 `ShowWindow`，避免"深色空窗闪一下"；另有 3.5s 兜底定时器，导航失败或信号全丢时仍然显示（修掉"导航失败则窗口永不出现"）。
6. 渲染层用 `bootStage(skeleton|interactive|full)` 上报首屏阶段，宿主只记时间线、不驱动显示（原因见 §8.6：骨架信号恒晚于导航完成）。
7. 启动 helper 子进程，开始 SMTC 轮询。

### 6.2 脚本运行时与消息泵
- 单 context、单线程。宿主事件 → `postTask(lambda)` → UI 线程定时器（`WM_TIMER` id `0x7101`）每 tick 泵出队列 → 调 `JS_Call`。
- 支持 `Promise` 微任务（`JS_ExecutePendingJob`），异步 API（如 `httpGet`）返回 Promise。
- 异常处理：C 函数返回异常值时立即 `reportException`（`JS_GetException` + stack），避免异常滞留导致后续调用异常（本轮修过一个真实案例，见 §10）。
- `ScriptRuntime` 继承 `enable_shared_from_this`，异步回调持 `weak_ptr`：宿主已析构则直接放弃回调，不解引用已销毁对象。

### 6.3 宿主能力面（`window.__native.*`，54 个方法）
按域分：
- 文件（11）：`fsRead/fsWrite/fsExists/fsStat/fsReaddir/fsMkdirp/fsRename/fsRm/fsRealpath/fsReadlink/fsCopy`
- 环境/注册表（6）：`getEnv/hostname/username/regGetValue/regEnumSubKeys/expandEnv`
- Shell 与图像（8）：`folderPath/pidlToPath/iconPngFor/shellIconLocation/shellIconPng/pngEncode/shellOpen/openMusicFolder`
- 窗口（12）：`sendToBottom/fillScreen/minimizeWindow/restoreWindow/restoreWindowNoFocus/showWindow/focusWindow/isMinimized/isVisible/isFocused/isLoading/displayInfo`
- 任务栏（3）：`appBarGetState/appBarSetState/ensureTaskbarVisible`
- 系统（6）：`activateRunningWindow/getAutostart/setAutostart/pickWallpaperDialog/trayPopup/quitNow`
- 媒体（4）：`mediaAvailable/mediaStart/mediaStop/mediaCommand`
- 助手（1）：`helperRequest`（一次请求/响应，请求 id 配对）
- 网络（1）：`httpGet(url, headers, timeoutMs, maxBytes) → Promise<{status, retryAfter, body}>`
- 通道（2）：`postToWeb/log`

渲染层不直接调 `__native`：宿主 JS 与渲染层通过 WebMessage（JSON 字符串）通信，宿主侧统一做权限与路径校验。

### 6.4 Node 兼容层（自研，刻意窄）
只覆盖项目实际用到的面：
- `prelude.js`：`Buffer`（含 `subarray`/`slice`/`readUInt32LE` 等常用面）、`process.env/argv/platform`、`console`、`setTimeout/setInterval/setImmediate`、`queueMicrotask`。
- `fs`：同步读写（`readFileSync/writeFileSync/existsSync/statSync/readdirSync/mkdirSync/renameSync/unlinkSync/copyFileSync`）。
- `path`：`join/resolve/basename/extname/dirname/sep`。
- `https`：`get` 返回最小 EventEmitter 风格响应（`on('data'/'end')`），底层是 `httpGet`。
- `os`：`homedir/hostname/platform`。
- `crypto`：`createHash('md5')`。
- `electron`：`app.getPath/setPath`、`app.on('ready'/'before-quit')` 等最小面。

**刻意不支持**：流（Stream）、`net`、`child_process`、`EventEmitter` 完整实现、`worker_threads`、原生模块。理由：这些一旦支持就要背 Node 语义包袱，而项目只需要"业务脚本能跑"。

### 6.5 WebView2 集成与自定义协议
- `matetv.local`：`AddWebResourceRequestedFilter` + 本地文件映射，页面以 `https://` 源加载（便于 CSP、`crossOrigin`、媒体自动播放策略）。
- `matetv-wallpaper://`：把用户选的壁纸（图片或大视频）流式喂给 `<img>/<video>`，不经 base64 IPC；响应带 `Access-Control-Allow-Origin: *`，让渲染层能做亮度采样画布（`sampleLuma`）而不被污染。
- `matetv-icon://`：把 Shell 提取的应用图标 PNG 按需喂给页面，避免一次性推送几千张图标。
- 出站/入站消息：`PostWebMessageAsString` / `WebMessageReceived`；导航期间消息入队，`NavigationCompleted` 后批量 flush（避免丢消息）。

### 6.6 媒体助手进程通道
- 协议：一行一个 JSON。请求带 `id`，响应按 `id` 配对；进度/状态走无 id 通道。
- reader 线程解析行 → `postTask` 回 JS；watchdog 线程 100ms tick 检查存活与超时。
- 崩溃重启策略：异常退出后 4s 退避重启；**连续 3 次"没有输出任何有效行"就放弃重启**并记日志（本轮修的缺陷，见 §10）；健康实例输出首行即清零失败计数。
- `stop()` 保证有界返回（等待 reader/watchdog join，超时则放弃）。

### 6.7 网络层
- 网络策略（2026-12-25 重做，单机离线优先）：
  - 渲染层彻底离线：`index.html` CSP `connect-src 'none'`，页面内不再有 `fetch`；天气/定位等只读 JSON 请求经 bridge `window.desktop.httpGet(url, timeout)` → 宿主 `http-get` 白名单（仅 `api.open-meteo.com` / `api.bigdatacloud.net` / `get.geojs.io` / `api.ipapi.is`，仅 HTTPS GET，256KB / 10s 上限）。
  - 宿主 HTTP：`WinHttpOpen` 一律 `WINHTTP_ACCESS_TYPE_NO_PROXY`（直连），**不使用 `DEFAULT_PROXY`，不读也不依赖系统代理**；`httpGet(..., proxy, cb)` 仅在调用方显式传入代理地址时对当次请求用 `NAMED_PROXY`。歌词、更新检查、渲染层代理请求全部走此入口。
  - 检查更新（`origin_main/update.js`）：宿主直连 `api.github.com`（8s 超时 / 256KB 上限），失败静默返回 `ok:false`，UI 提示「检查更新失败，请稍后重试」。不启动任何进程、不读第三方代理配置、不改系统代理。
- `httpGet` 每次请求起一条工作线程，登记在 `std::vector<pair<thread, done_flag>>`；新请求到达时先回收已完成线程，不裸 detach。
- `shutdownHttp()`：最多等 2s，未完成的 detach（进程即将退出）。
- 超时用 `WinHttpSetTimeouts` 四段统一设置；实测**不是硬上限**（配置 1500ms，实际 3.8–5.0s 才回调，因为 WinHTTP 内部会重试连接）。
- 重定向显式跟随（`WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS`，最多 10 跳）：更新检查依赖 `releases/latest` 的 302。
- 项目实际使用的端点：`api.open-meteo.com` / `api.bigdatacloud.net` / `get.geojs.io` / `api.ipapi.is`（天气与定位，经宿主白名单）、`lrclib.net`（歌词）、`music.163.com`（搜索/歌词兜底）、`api.github.com`（版本检查）、`github.com`（下载页，系统浏览器打开）。

### 6.8 退出流程
`WM_MT_QUIT (0x8003)` → JS `__onShutdown`（落盘 config、关闭窗口）→ 拆 WebView2 → `scriptRuntime.shutdown()`（释放 context）→ `SystemManager::shutdownHttp()`（≤2s）→ helper `stop()` → 退出。实测从发消息到进程结束 0.10–0.75s。

---

## 7. 功能清单（重写版已实现）

- 壁纸层：默认渐变 / 自定义图片 / 视频壁纸；亮度采样自动调节前景明暗；玻璃与光晕开关。
- 音乐卡片：SMTC 读取任意播放器；封面、歌名、歌手、进度、上一首/播放/下一首；歌词（LRCLIB 优先，网易云兜底，逐行高亮）。
- 时间天气胶囊：时钟、日期、农历、天气（open-meteo 等，可关）。
- 应用 Dock：从开始菜单扫描应用（含快捷方式解析、图标提取缓存），文件夹/壁纸/视频分类，最近使用与常用频次。
- 桌面组件页：多页横滑、`organize` 组织模式（拖拽增删卡片、恢复全部）。
- 控制中心：WiFi、蓝牙、护眼、深色模式、亮度、音量（走 helper 的系统能力）。
- 设置：玻璃/光晕/开机自启/全屏/歌词/时间天气/壁纸选择与预设/组织/恢复卡片/检查更新/退出。
- 搜索：文件名/应用名即时检索。
- 托盘菜单 + 全局热键：`Ctrl+Alt+M`（显示并置底）、`Ctrl+Alt+H`（最小化/还原）。
- 任务栏自动隐藏（AppBar），鼠标触底唤出。
- 开机自启（注册表 Run 项）、检查更新（GitHub Release）。
- 单实例与已有窗口激活。

---

## 8. 性能实测（可复现）

环境：同一台 Windows 机器，`bin/` 直接运行，测量脚本见 §9。

| 指标 | 数值 | 口径 |
|---|---|---|
| 冷启动到窗口可交互 | 约 1.0s（系统有代理配置，3 次中位 1.04s）／约 3.0s（系统直连） | 从 `CreateProcess` 到主窗口可见且已 SHOW，见 §8.6 |
| MateTV.exe 自身工作集 | 29.5MB（180s 恒定） | `WorkingSet64`，仅主进程 |
| **整棵进程树工作集** | **482–502MB** | MateTV + helper + 全部 7 个 msedgewebview2 求和 |
| └ msedgewebview2 合计 | 423–444MB | 浏览器/GPU/utility/renderer |
| └ matetv-helper | 21.4–21.8MB | |
| 线程数 | 启动 16 → 稳态 12–13 | 主进程 |
| 120s 常驻 CPU | 1.4s | 主进程累计 CPU 时间 |
| 退出耗时 | 0.10–0.75s，rc=0 | 发 `WM_MT_QUIT` 到进程结束，5 次取样 |
| 产物体积 | `bin/` 41.75MB；exe 4.51MB | |
| └ 字体 | 24.35MB（3 个 TTF，各约 8MB） | HarmonyOS Sans SC Regular/Medium/Semibold 全字重 |
| └ WebView2Loader.dll | 195KB | |
| └ 脚本与页面 | 336KB（js 155KB + renderer js/css/html 181KB） | |

对照原版 Electron 0.2.5：安装包 141MB、解包主程序 250MB。

### 8.5 三场景对照实测（评审后补测，脚本 `scripts/mem_profile.ps1` / `startup_exit.py` / `activity_profile.ps1`）

口径修正：此前只报"工作集（WS）"，工作集含共享代码页与映射文件，直接相加会高估独占内存。补充私有工作集（Private Working Set）与私有字节（Private Bytes）。GPU 利用率按实例名中的 pid 归属到本进程树；静态桌面下两版 GPU 引擎利用率均为 0%。

| 场景 | 进程数 | Σ 工作集 | Σ 私有工作集 | Σ 私有字节 | 静态 CPU（30s 均值，树内） |
|---|---|---|---|---|---|
| 重写版 完整 UI | 9 | 497.7MB | **173.5MB** | 316.1MB | **1.19%** |
| 重写版 空白页 | 9 | 383.7MB | 85.7MB | 149.0MB | — |
| 原版 Electron | 6 | 467.2MB（峰值 483.5） | **172.2MB**（峰值 190.4） | 310.3MB | **5.18%** |

- **私有工作集几乎相同（173.5 vs 172.2MB），工作集重写版反而高约 30MB → 内存没有收益**，此前"内存收益待验证"应改为"无内存收益"。
- 空白页 vs 完整 UI 的差值（85.7 → 173.5MB，约 88MB）即页面内容成本（壁纸、182 个图标、字体、卡片），与 Electron 的页面成本同量级。
- 静态 CPU 重写版低约 4 个百分点（1.19% vs 5.18%），这是目前唯一被证实的运行时收益。
- 冷启动到窗口可见：约 **1.0s**（2026-12-25 网络层重做后与系统代理状态无关，3 次中位 1.02s）；历史同口径原版 Electron 1.94s。2026-12-24 拆开测了三轮，两次归因错误与最终结论都在下一节：宿主的同步初始化不是原因；真正拖慢的是 `nav_starting → nav_done` 那 2.1s，与 WebView2 直连/代理路径有关，2026-12-25 通过"渲染层离线 + 固定本机死端口代理"彻底消除。
- 退出（显式退出消息）：重写版 0.07–0.16s，rc=0；原版关窗为"隐藏不退出"（常驻设计），退出路径不可直接对照，未据此下结论。

### 8.6 启动时间线分解（宿主 + 渲染层双侧埋点，`[boot]` 日志）

此前把启动慢归因为"24MB 字体 + 182 图标经自定义协议逐条应答"。加了五个时间点埋点后（进程入口 / 窗口创建 / WebView 环境创建 / 导航开始 / 导航完成 / 骨架就绪 / 核心交互可用 / 完整首屏），**这个归因被证伪**：

| 阶段 | 区间（相对进程入口） | 耗时 |
|---|---|---|
| 进程入口 → 窗口创建 | 0 → 12ms | 12ms |
| 窗口创建 → WebView2 环境与控制器就绪 | 12 → 34ms 起算，导航在 727–1074ms | **700–1040ms** |
| 导航开始 → 文档提交、首个资源返回 | 1074 → 2026ms（渲染层 `probe`） | **约 950ms** |
| 全部首屏资源下载完成（HTML/CSS/JS/三份字体） | 2026 → 2130ms | **约 105ms** |
| JS 执行 + 配置/应用/设置 IPC + 首屏构建 | 2130 → 2290ms | 160ms |
| 骨架（壁纸已解码 + 双帧确认上屏） | → 2534ms | 244ms |
| 骨架 → 导航完成 | 2534 → 3210ms | 约 400–680ms |

关键事实：
- 三份 HarmonyOS Sans 字体合计 24MB，`responseEnd` 在 2053–2054ms，`duration` 仅 17–18ms——**字体不是启动瓶颈**，子集化/ WOFF2 也不会让窗口更早出现。
- 全部首屏资源（含字体、5 个 JS、样式）从开始到齐备只花约 105ms。
- 最大两块是 **WebView2 环境创建（约 1s）** 与 **导航提交到首资源返回（约 1s）**。
- 归因边界（评审后收紧）：字体、普通资源下载、首屏 JS 构建已被数据排除，但"导航开始 → 文档提交 → 首个资源返回"这约 950ms **来源未完全确定**，不能笼统记作"WebView2 内部开销"。要拆开需要分别测量：WebView2 内部导航、宿主自定义资源处理（`WebResourceRequested` 本身就是宿主可介入的环节）、响应创建、线程调度。这条标注的作用是防止后续优化建立在错误归因上，不代表现在要改启动代码。
- 渲染层的 `skeleton` 信号**恒晚于 `NavigationCompleted`**（实测晚 390–400ms）：`window load` 只比导航完成早约 10ms，而骨架要等 `app.js` 的异步启动链（getConfig → getApps → getSettings → buildHome → 壁纸解码 → 双帧）走完。因此"用骨架信号提前显示窗口"这条路不成立，已按只观测、不驱动显示实现；这一项**已结案**，不再列为待优化项。
- 复测（2026-12-24，含 P0-1 / P0-2 修复的构建，`scripts/startup_exit.py` + `[boot]` 日志）：`window_create +10ms`、`webview_create +24ms`、`navigate +720ms`、`nav_done +2861ms`、`web_skeleton +3247ms`（晚于导航完成 386ms）、`web_full +3255ms`、`web_interactive +3263ms`；三次冷启动 3.40 / 2.88 / 2.91s，原版 Electron 同口径 2.04 / 1.94 / 1.94s。上表数字是单次样本，导航完成在 2.86–3.21s 之间随机器状态波动；各段相对结构与归因结论（环境创建约 1s、导航段约 950ms 来源未定、字体与资源下载不是瓶颈、骨架恒晚于导航完成）不随之改变。

- **2026-12-24 启动优化轮（本轮）**：把 `+24ms → +720ms` 这段盲区补上埋点后重测，"约 950ms 导航段来源未定"与"宿主同步段拖慢导航"两个疑问都有了结论，而且都与原假设相反。

  新增观测点：宿主 `env_ready` / `controller_ready` / `view_ready` / `nav_starting`（为此新增 `NavigationStarting` 订阅，此前只有 `NavigationCompleted`）；`main.cpp` 的 `runtime_init_done` / `host_startup_done` / `prelude_done` / `mainhost_done` / `start_call_begin` / `start_call_end`；组合根 `main_host.js` 的 `host_*` 分段（相对 `__startHostApp` 起点，用前缀与宿主侧 `[boot]` 行区分）。

  优化前 3 次冷启动分段（ms）：

  | 阶段 | 第 1 次 | 第 2 次 | 第 3 次 |
  |---|---|---|---|
  | `webview_create` / `env_ready` | 42 / 100 | 27 / 38 | 26 / 38 |
  | `start_call` 同步段（含 `scan_apps`） | 412→1231（**819**，scan 537） | 87→868（**781**，scan 585） | 86→795（**709**，scan 512） |
  | `controller_ready` | 1238 | 874 | 801 |
  | `navigate` → `nav_starting` | 1244 → 1262 | 877 → 897 | 805 → 825 |
  | `nav_done`（= 窗口可见） | 3397 | 3009 | 2964 |
  | `web_skeleton` | 3792 | 3417 | 3335 |

  结论一（更正上一条的归因边界，但没能落实为可用修复）：那约 950ms 不是宿主资源链路——资源由 `SetVirtualHostNameToFolderMapping` 把目录直接映射给 WebView2，宿主根本不参与应答。`nav_starting → nav_done` 实测 2101–2139ms。传入**任意非空** `AdditionalBrowserArguments` 后该区间降到 121–413ms，但逐项对照证明这与参数内容无关，机制未查明，已全部撤销。

  参数逐项对照（同一构建、同一台机器；工具 `build/measure_rewrite.py`，口径 = `CreateProcess` → `FindWindowW("MateTVDesktopWnd")` 且 `IsWindowVisible`，每轮 3 次取中位）：

  | 轮次 | browserArgs | 三次（s） | 中位（s） |
  |---|---|---|---|
  | R0 | 8 项（含 `--disable-component-update`） | 1.082 / 1.134 / 0.990 | **1.082** |
  | R1 | 7 项（移除 `--disable-component-update`） | 1.527 / 1.008 / 1.001 | **1.008** |
  | R2 | 2 项（`background-networking` + `features`） | 1.576 / 0.989 / 1.001 | **1.001** |
  | R3 | 仅 `--disable-background-networking` | 1.505 / 1.004 / 0.998 | **1.004** |
  | R4 | 仅 `--disable-features=OptimizationHints,MediaRouter` | 1.531 / 0.983 / 1.042 | **1.042** |
  | R5 | 空 | 3.133 / 3.020 / 3.036 | **3.036** |
  | R6 | 仅 `--disable-features=OptimizationHints` | 1.023 / 1.026 / 1.012 | **1.023** |
  | R7 | 仅 `--disable-features=MediaRouter` | 1.059 / 1.003 / 0.985 | **1.003** |
  | R8 | `--disable-features=NoSuchFeatureXyz123`（不存在的 feature） | 0.990 / 1.005 / 1.047 | **1.005** |
  | R9 | 仅 `--no-first-run`（与首屏无关） | 1.024 / 1.027 / 0.977 | **1.024** |
  | R10 | 空 + `get_AdditionalBrowserArguments` 返回 `nullptr` | 3.129 / 2.983 / 3.009 | **3.009** |
  | 复测 | 空 / `--no-first-run` 交替 | 3.023 / 2.973 / 2.993 与 1.087 / 1.003 / 1.008 | 2.993 / 1.008 |
  | 最终 | 无参数（当时撤销后的状态，非当前发布版） | 3.123 / 3.006 / 3.022 | **3.022** |

  这张表否掉三条假设：①**不是"关掉后台网络活动"的功劳**——用一个不存在的 feature 名（R8）效果与精心挑的清单相同，用一个与首屏无关的 `--no-first-run`（R9）也一样，效果只取决于"是否提供了非空片段"；②**不是命令行差异**——两种状态下 `msedgewebview2.exe` 浏览器进程命令行逐字相同（唯一差异是 mojo 管道名里的 pid），差异只能发生在 WebView2Loader / 运行时内部；③**不是空串与 `nullptr` 的契约问题**——让 getter 在未设置时返回 `nullptr`（R10）仍是 3.009s。顺带确认 `get_TargetCompatibleBrowserVersion` 不可返回 `nullptr`：那样环境创建直接失败，三轮全部 30s 超时无窗口（已回退）。

  因此这 2s 的来源至今不明，副作用也无法评估（最坏情形是它跳过了某项初始化检查）。按"不保留用途不明的裁剪项"，`774b4d1` 整体撤销，`EnvOptions` 回到不设置任何参数的状态。

  结论二（推翻本轮自己的第一个假设）：`__startHostApp` 同步段（709–819ms）**不是** navigate 晚的原因。`controller_ready − webview_create` 稳定在 ~800–880ms，同步段原本藏在这段时间里并行执行；把同步段缩到 215ms 后 `controller_ready` 仍在 ~850ms，navigate 时刻不变。对照实测（只摘掉应用列表缓存、其余保持）`nav_done` 为 950/946ms，与保留缓存时的 956/987ms 一致。

  结论三：剩下的固定成本是 `controller_ready` 那段 ~800ms，属 WebView2 创建控制器本身，本轮未再尝试压缩。

  最终形态 3 次冷启动分段（无 browserArgs，应用列表缓存与埋点保留）：

  | 阶段 | 第 1 次（磁盘冷） | 第 2 次 | 第 3 次 |
  |---|---|---|---|
  | `webview_create` / `env_ready` | 33 / 89 | 24 / 36 | 25 / 37 |
  | `start_call` 同步段（含 `scan_apps`） | → 471（scan 15） | → 219（scan 15） | → 212（scan 15） |
  | `controller_ready` → `navigate` | 764 → 768 | 825 → 827 | 846 → 849 |
  | `nav_starting → nav_done` | 2124 | 2124 | 2119 |
  | `nav_done` = 窗口可见 | 2906 | 2966 | 2984 |
  | `web_skeleton` / `web_interactive` | 3315 / 3341 | 3487 / 3516 | 3463 / 3481 |

  `scripts/startup_exit.py` 同口径（`CreateProcess` → 窗口可见且已 SHOW）：优化前 3.40 / 2.88 / 2.91s（中位 2.91s），撤销参数后 3.12 / 3.01 / 3.02s（中位 3.02s），原版 Electron 同轮 1.94 / 1.94 / 1.98s（中位 1.94s）。**到这里为止本轮确实没有取得收益**（3.02 vs 2.91s，落在同配置重复测量的 ±0.15s 波动内）；收益是在后面那次隔离实验定位到真因、并采纳修复之后才出现的，且带前置条件。

  应用列表缓存这一项对启动时间**没有**贡献，之所以保留：进程刚启动时 `scanApps()` 必然同步全扫（247 个 .lnk + 3 个 Uninstall 注册表根），正常 500–585ms，磁盘冷或杀毒扫描期间实测抖到 **12.9s**；缓存把它压到 15ms，消除的是这种抖动而不是启动时长。

  - **隔离归因实验（同日晚，每轮独立 `webview2` profile）**：上一节的对照全部复用同一个 userData 目录，"首次运行 / 缓存态"没有排除，因此重做了一次隔离实验——每轮新建独立用户数据目录、启动前确认无残留进程、A/B 逐轮交替、每轮记录新建浏览器进程 PID 与实际命令行。

  | 组 | browserArgs | 窗口可见（s） | 中位 | `nav_span`（ms） |
  |---|---|---|---|---|
  | A | 空（宿主构造默认串） | 3.308 / 3.239 / 3.211 | 3.239 | 2144 / 2187 / 2178 |
  | B | `--no-first-run` | 1.184 / 1.182 / 1.129 | 1.182 | 173 / 161 / 152 |

  差异在干净目录下稳定复现，每轮浏览器 PID 均不同（无进程复用），运行时版本固定 159.0.4402.78。关键在取证件：**A 组"什么都不设"时 getter 返回的并不是空串，而是 47 个字符**——

  ```
  [env] get_AdditionalBrowserArguments len=47 val=[--no-proxy-server --force-device-scale-factor=1]
  ```

  **此处更正一个此前写错的归因**：这串不是 WebView2Loader 自动注入的，而是宿主自己的 `EnvOptions` 构造函数（`src/host/webview_host.cpp`）里硬编码的初始值，注释写着"与原版对齐"，即沿用了 Electron 版的 `--no-proxy-server`。实验钩子用 `put_` 覆盖它才产生差异。也就是说，真正被改动的从来不是"Loader 的默认行为"，而是**我们自己的发布默认值**。

  把这段默认值拆开逐项测：

  | 组 | 传入参数 | 窗口可见（s） | `nav_span`（ms） |
  |---|---|---|---|
  | C1 | `--no-proxy-server` | 3.116 / 3.119 | 2152 / 2152 |
  | C2 | `--force-device-scale-factor=1` | 1.089 / 1.149 | 158 / 141 |
  | C3 | 两个都传（= 旧默认） | 3.119 / 3.096 | 2142 / 2129 |
  | E1 | `--force-device-scale-factor=1 --proxy-server=direct://` | 3.180 / 3.092 | 2170 / 2138 |
  | E2 | `--proxy-server=direct://` | 3.167 / 3.193 | 2187 / 2147 |

  结论：元凶是 **`--no-proxy-server`**，且不止它一个——`--proxy-server=direct://` 同样慢，说明**只要显式指定代理配置**，首份文档加载就多等约 2.1s；把代理参数完全去掉则不慢。宿主在这 2.1s 内没有阻塞（同步段 471ms 已结束、`controller_ready` 764–846ms）。

- **修复已采纳（产品行为变更，2026-12-24 批准）**：`EnvOptions` 的初始串改为只含 `--force-device-scale-factor=1`，不再传任何代理参数，WebView2 由此跟随系统代理设置。同时新增一行 `[env] browserArgs=` 诊断日志，记录最终交给 WebView2 的完整参数串（该串还会随 `MATE_VERIFY_SHOT` / `MATEV2_NO_SANDBOX` 变化），避免日后再次靠猜。

  它不是免费收益，验收把三种系统网络状态都跑了（`HKCU\...\Internet Settings` 切换，测完恢复）：

  | 系统代理状态 | 窗口可见（s） | 中位 | 本地首屏 | 天气 |
  |---|---|---|---|---|
  | 代理正常（`127.0.0.1:7897`，本机实际配置） | 1.143 / 1.021 / 1.037 | **1.037** | 完整 | 10° 晴·东京都（完整） |
  | 代理不可用（`127.0.0.1:1`，连接被拒） | 1.074 / 1.025 / 1.041 | **1.041** | 完整 | `--°` 占位，无弹窗无阻塞 |
  | 代理黑洞（接受连接但永不响应） | 1.224 / 1.026 / 1.052 | **1.052** | 完整，smoke 优雅退出 code=0 | `--°` 占位 |
  | 系统直连（`ProxyEnable=0`） | 3.091 / 3.012 / 3.009 | **3.012** | 完整 | 4° 晴（定位失败，无城市名） |

  **必须写明的边界**：只有系统存在代理配置时才快（约 1.0s）；系统直连时仍约 3.0s，与修复前相同，本项改动在该环境下没有收益。三种代理状态下本地首屏都不受影响，这是本次验收的门槛，已通过。

  直连态慢在哪：**尚未定位，只有两条互相矛盾的线索，不能当结论。**

  线索一（否掉了自己前一次的猜测）：在直连状态下按 120ms 间隔采样 `netstat`，浏览器进程会向多个外网地址（Cloudflare `2606:4700:20::`、OVH `51.81.167.44`、DigitalOcean `2400:6180:`、Azure `2603:1046:` 的 :443）发 `SYN_SENT` 并挂起数秒。但正常网络下复测时，这些 SYN 首次出现在 **3411ms**，已经晚于 `nav_done`（约 3000ms）——它们属于导航完成后渲染层的天气请求，不在阻塞窗口内。此前"时间窗与那 2.1s 重合"的说法据此作废。

  线索二（相关但未确立因果）：本机 DNS（路由器 `192.168.1.1`）对 `wpad` 的 A 查询耗时 **3665ms** 且无结果，而 `wpad.localdomain` 仅 22ms；WPAD（自动代理发现）正是"未指定固定代理"时 Chromium/WinINET 会走的路，方向上能解释"有固定代理就快、其他都慢"。但它解释不了 `--no-proxy-server` 为何也慢（该参数本应跳过自动发现），且非管理员权限下无法改 hosts 或 `pktmon` 抓包来确认浏览器是否真的发了这个查询，DNS 缓存取证也因权限拿不到内容（`Record count: 0`）。因此**只记录为线索**。

  网络状态不是变量：上述三态数据在"网络波动"之后的正常网络下复测过——直连 3.048 / 3.054 / 3.032s（中位 3.048）、代理 1.059 / 1.002 / 0.999s（中位 1.002），同时刻直连访问 `api.open-meteo.com` 返回 200、`www.gstatic.com/generate_204` 返回 204，说明直连是通的，3.0s 不是断网造成的。

  验收附带确认：`--force-device-scale-factor=1` 生效（DOM 报告 `dpr:1`）；`imgsLoaded 31/32`、`homeCards 3`、音乐卡片与 Dock 正常；smoke 通过（窗口 1.8s、工作集 29.9MB、优雅退出 code=0）；窗口可见仍由 `nav_done` 触发，未改动显示时机、控制器创建与首屏生命周期。

- **性能主线冻结（2026-12-24 决定）**：启动优化到此为止，不再改动以下三项——①WebView2 控制器创建（~800ms 固定成本）；②骨架信号驱动的显示时机（已实测骨架恒晚于 `NavigationCompleted`，无收益）；③首屏生命周期（导航完成 → 骨架的 330–423ms）。唯一落地的改动是移除 `--no-proxy-server`（见上），它属于配置默认值的修正，不是启动架构调整。冷启动数字此后按条件表述：**系统有代理配置时约 1.0s；系统直连时约 3.0s**，不再给单一数字。（2026-12-25 已消除直连态差距，见下条。）

- **2026-12-25 网络层重做（单机离线优先，启动彻底不依赖系统代理）**：
  - 启动阻塞复测：系统代理关闭（或系统代理端口未监听回退直连）时，`nav_starting → nav_done` 恒约 2.13s；`--no-proxy-server`、`--proxy-server=direct://`、PAC 返回 DIRECT、`--dns-prefetch-disable`、`--disable-features=AsyncDns`、后台网络裁剪组合、`--host-resolver-rules` 全部无效（仍约 3.0s）；显式固定 `--proxy-server=127.0.0.1:1`（端口不监听）即降到约 0.15s。系统 `ProxyEnable=1` 但只留空让 WebView2 跟随系统、端口无监听时也会回退 3.0s。
  - 重做后：渲染层彻底离线（CSP `connect-src 'none'`，移除页面 `fetch`；天气/定位经 bridge 白名单交宿主 WinHTTP），WebView2 只加载本地虚拟主机与 `matetv-*` 自定义协议，固定 `--proxy-server=http://127.0.0.1:1`，不读取、不依赖系统代理。宿主 WinHTTP 全部改 `WINHTTP_ACCESS_TYPE_NO_PROXY` 直连；应用不启动任何进程、不读也不改系统代理。不再需要维护 bypass 域名列表。
  - 实测（系统代理关闭）：窗口可见 1.006 / 1.017 / 1.020s（中位 1.017s）；DOM 与旧版一致（`imgsTotal 32` / `imgsLoaded 31` / `homeCards 3` / `dpr 1`）；天气完整（17° 毛毛雨 深圳，经宿主直连）。检查更新直连成功（`ok:true latest:"0.2.5"`）。回归：smoke 窗口 1.2s、code=0；`settings_persist_test -Case all` failures=0；`gui_interaction_test` 0；`recovery_test -Case browser` fail=0；`nc_test` 0。
  - 说明：`host_test` 的 `http.redirectFollow` 仍失败，因为该用例直连 `github.com`（当前网络直连不可达，仅 `api.github.com` 可达）；`host_test` 的 200/404/超时/shutdown 均通过。

---

### 8.7 WebView2 进程故障恢复（本轮主线，已实测）

**设计原则**：渲染进程退出与浏览器主进程退出不是同一类故障，不能共用一套动作。策略集中在一个无副作用的纯逻辑状态机 `src/host/recovery_policy.h`，`WebViewHost` 只做事件转发与执行。

| 故障类型 | 处理 | 不做 |
|---|---|---|
| `RENDER_PROCESS_EXITED` / `RENDER_PROCESS_UNRESPONSIVE` | 对当前控件 `Navigate` 重载，上限 2 次 | 不重建环境 |
| `BROWSER_PROCESS_EXITED`（`ProcessFailed`） | 标记 `browserLost`，排队一次重建 | 不对已死环境 `Navigate` |
| 环境级 `BrowserProcessExited` | `exitKind=FAILED` 时同样排队重建；`exitKind=NORMAL` 只记录 | 不把正常关闭当崩溃 |
| `FRAME_RENDER_PROCESS_EXITED` | 记录 kind/reason/description | 不默认刷新整页（本 SDK 无 `get_FrameInfosForFailedProcess`，无法定位具体 Frame） |
| `UTILITY` / `GPU` / `SANDBOX_HELPER` / `PPAPI` / `UNKNOWN` | 只记录，等运行时自愈 | 不触发全局重载 |
| 应用主动关闭 | `policy.closing` 置位 + `generation_++`，所有入口失效 | 晚到事件不得重建窗口 |

**事件协调与生命周期**
- 两个事件顺序不保证。去重靠 `beginRebuild`（`browserLost` 已置位 + `rebuildPending` 未清 + `rebuilds < 2`），乱序到达的第二个事件只记一条拒绝日志。
- 环境事件单独到达时能独立驱动重建：用 `MATE_RECOVERY_IGNORE_PROCESSFAILED=1` 屏蔽 `ProcessFailed(BROWSER_EXITED)` 实测，`rebuildBegins=1`、重建完成、页面恢复。
- 重建在消息循环里执行（`PostMessage(WM_MT_WEBVIEW_REBUILD)`），不在 COM 事件回调栈内销毁对象；`teardownWebView()` 先 `generation_++` 再释放，旧代次的异步回调全部被 gen 校验丢弃。
- 重试上限按**时间窗口**计：30 分钟内最多 2 次重建（`rebuildStamps` 滑动窗口）。桌面常驻场景下"每次运行固定 N 次"会让长期运行中的偶发崩溃更快触顶，窗口滚动既能抑制崩溃循环（窗口内第 3 次就拒绝并锁存 `gaveUp`），又不至于把几小时后的偶发故障也算到同一笔账上。
- 达上限后的可见行为：先写 `manual restart required` 日志、发一次托盘气泡；确认 WebView 控件销毁后，宿主窗口用纯 GDI 绘制原生静态提示（不依赖 WebView/渲染层/IPC），托盘菜单提供「重新启动界面」。手动重试清 `gaveUp`、开新一轮自动恢复预算（**不消耗**自动次数），但仍受 generation 隔离与单实例约束；恢复过程中重复点击会被拒绝并记日志。选择手动重试而不是自动重启进程，是为了不让"崩溃—重启—再崩溃"变成用户无法中止的循环。

**实测结果（同机、同配置，`scripts/recovery_test.ps1`）**

| 场景 | 结果 |
|---|---|
| 渲染进程强杀 | 页面恢复，`reloadRender=1`、`rebuildBegins=0`，像素差 0.21%（容差 2%） |
| 浏览器主进程强杀 | `rebuildBegins=1 / done=1`，重建耗时约 457ms（`+5284ms → +5741ms`），窗口保持可见，像素差 0.22% |
| 两个事件都到达（乱序天然复现） | 第一次触发重建，第二次被上限/去重拒绝，无第二次重建 |
| 恢复过程中主动关闭 | 退出码 0，未重新唤起窗口（`rebuild skipped: closing`） |
| 连续故障 3 次 | 窗口内第 3 次被拒（`rebuildBegins=2`），日志 `retry limit reached`，托盘提示 1 次，进程仍存活可正常退出 |
| 达上限后 WebView 已销毁（`-Case gaveup`） | 原生失败提示正常绘制（`failure screen painted 1920x1080`）；改 1280×720、最小化/恢复后提示仍在；`png_probe.py` 判 `fail-screen`（meanLuma 26.9 / darkRatio 0.986 / dominantRatio 0.951） |
| 达上限后手动重试（`WM_MT_WEBVIEW_RETRY`，与托盘同一入口） | `user retry accepted ... rebuild #3 (budget reset)` → 重建完成 → 页面恢复（音乐卡片 DOM `present`，判 `normal`：meanLuma 116.8）；重试进行中再发一次被拒（`rebuild already in progress`） |
| GPU 进程退出 | 无重建、无重载，应用继续运行 |
| 正常退出 | 无任何恢复动作，退出码 0 |

**业务状态恢复（不只看窗口回归）**
- 媒体：渲染层页面加载期间消息会被丢弃，因此宿主在导航完成后主动补发一份当前快照（`media.replay()`），web 桥接层对 `media-state` / `media-progress` 缓存最后值并在订阅时回放，覆盖"推送早于订阅"的竞态。
- 实测（`SMOKE_MEDIA` 假数据）：重建后 0.6s 的 DOM 快照即为 `is-active is-playing has-cover`，曲目、时长、封面、进度条、上一首/播放/下一首按钮全部到位；进度按 1Hz 正常推进（45s → 47s），**没有重复计时器或重复播放**。
- 命令链路：恢复后发一次 `toggle`，宿主侧真实状态从 `playing` 变 `paused`（新页面读到 `is-paused`），再发一次能切回 `is-playing` —— 说明命令真的到达媒体层，且一次点击只执行一次（无重复监听），不是"只改按钮外观"。
- **恢复策略定义**：恢复后**不自动续播、不自动发送任何播放命令**，只把宿主已持有的状态推回页面；正在播放的外部播放器不受影响，用户看到的界面与真实播放状态一致。
- 设置：关键状态在宿主侧（`config.json`），关键开关变更即同步落盘；写失败时宿主把内存值回滚到旧值，渲染层按宿主返回的权威值把开关弹回并提示「设置未保存，请重试」，不会出现"界面已关掉、磁盘没变"的假成功。实测探针写入 `lyrics=false` → 宿主立即落盘 → 重建后新页面读到 `false` → 退出重启后仍 `false`；人为把 `config.json` 置只读制造失败时，DOM 快照读到 `toggle.set-lyrics=true`（已弹回）、`toast=设置未保存，请重试`，磁盘仍为 `true`（详见 §11 第 7 条）。
- 连续快速切换 + 故障时保存（`-Case settings-race`）：一次连发三条写入 `lyrics=0, glow=0, lyrics=1`（同一 key 两次），并在快照出现后立刻强杀浏览器进程。重建后读到 `lyrics=true, glow=false`，`config.json` 与页面一致 —— 多 key 不互相覆盖、同一 key 以后写为准、故障时保存不丢失。仍未覆盖的是"两个进程同时写同一文件"这类跨进程竞争（本应用只有一个写者）。
- 落盘时序（`scripts/settings_persist_test.ps1`，独立于恢复链路）：在"设置生效那一瞬"直接 `Stop-Process -Force` 宿主（不 flush、不走退出流程），磁盘上已是新值；同一开关连切 4 次后强杀，最终值等于最后一次且 4 次写入各有 `[config] save ok` 记录；`MATE_VERIFY_FORCE_DEBOUNCE=1` 退回纯防抖做负向对照，3/3 轮都丢——这条对照用来证明前面几条不是碰巧通过。详见 §11 第 7 条。

---

全部脚本在 `scripts/`，用真实 QuickJS、真实兼容层、真实 WinHTTP；只有必须隔离的宿主能力打桩。

| 脚本 | 覆盖 | 当前结果 |
|---|---|---|
| `nc_test.py` | 真实 QuickJS + 真实 `node_compat` + 真实 SystemManager（窗口/网络打桩），48 条断言：Buffer/fs/path/https/URL/图标/快捷方式解析/异常残留 | failures=0 |
| `host_test.py` → `helper_restart_test` | 真实 NativeHelper + 桩助手：崩溃重启、连续失败放弃、`stop()` 有界 | 重启 1 次 OK；放弃重启 attempts=3 after6s=3 OK |
| `host_test.py` → `http_test` | 真实 WinHTTP：200 / 重定向跟随 / 404 / 超时 / shutdown 有界 / shutdown 后再请求 | 6/6 通过（shutdown 2047ms） |
| `gui_interaction_test.ps1` | 真实交互：窗口、热键（真实按键事件）、置底 Z 序、托盘菜单弹出与取消、图标、渲染进程强杀恢复、优雅退出 | 8 项全通过 |
| `wallpaper_test.py` | 隔离 userData 下壁纸开/关像素对照 | DOM 一致，像素差 97.07%（壁纸层真实生效） |
| `smoke_test.ps1` | 冒烟：窗口就绪、内存、线程、截图、优雅退出 | 通过 |
| `stability_run.ps1` | N 秒常驻采样（进程树内存口径）+ 日志异常扫描 | 120s：0 异常、内存无增长 |
| `crash_restart_test.ps1` | 端到端杀 helper，观察自动重启与退出 | 通过 |
| `png_diff.py` | 像素级 PNG 对比（支持 RGB8/RGBA8、filter 0–4） | 工具 |
| `build/ab_test.py` | 视觉对照：A/B 像素差 + 同版本自噪声基线 | A/B 差 54px(0.0026%)，自噪声 843px(0.0407%) → 无视觉回归 |
| `mem_profile.ps1` | 三场景内存（完整 UI / 空白页 / 原版 Electron）：逐进程角色、WS、私有 WS、私有字节 | 见 §8.5 |
| `startup_exit.py` | 冷启动到窗口可见、退出耗时，两版对照 | 重写版 1.02s（2026-12-25 网络层重做后，与系统代理状态无关） vs 原版 1.94s（均为 3 次中位） |
| `activity_profile.ps1` | 静态常驻 CPU/GPU 引擎利用率（按 pid 归属） | 1.19% vs 5.18%；GPU 均 0% |
| `boot_frames.ps1` + 宿主 `MATE_VERIFY_SHOTS` | 启动中间帧取证：全屏逐帧截图；宿主侧按 `path@ms;...` 相对导航完成抓 WebView 内容（不受遮挡影响），并附 DOM 快照 | 见 §8.6 |
| `png_thumb.py` | 大截图等比缩小，便于人工比对（不依赖 PIL） | 工具 |
| `host_test.py` → `recovery_test` | 故障恢复策略纯逻辑状态机（`src/host/recovery_policy.h`）：类型分级、两事件乱序去重、崩溃循环抑制、时间窗口滚动、关闭失效、手动重试不占自动预算 | 89 条断言通过 |
| `recovery_test.ps1` | 真实进程故障：渲染强杀 / 浏览器强杀 / 恢复中关闭 / 连续故障 / GPU 退出 / 正常退出 / 设置持久化 / 连续切换 + 故障时保存 / 达上限原生提示 + 手动重试 | 9 个场景全通过，见 §8.7 |
| `settings_persist_test.ps1` | 落盘时序：改完即杀（3 个关键开关）/ 多项混改 / 同键连切 / 负向对照（退回纯防抖）/ 退出重启读回 / 写入失败闭环（只读注入 + DOM 快照 + Toast）/ 非法入参拒绝 / 关键项失败不吞已排队的合批任务 / 配置损坏隔离 | 9 个 case、60 条断言通过（`-Case all` failures=0），见 §11 第 7 条 |
| `png_probe.py` | 截图分类（亮度分布 + 4×4 降采样主色占比）：区分"原生失败提示"与"正常界面/暗壁纸"，避免只看文件大小 | 工具 |

方法论原则（希望评审时按同一标准检验）：不为通过而放宽断言；测试失败先定位根因；未实际执行的验证不得声称通过。

---

## 10. 已修复缺陷（工程记录，说明当前代码为什么长这样）

1. **NativeHelper watchdog 重启死锁**：watchdog 线程持锁时调用 `start()`，而 `start()` 内部又加同一把非递归 `std::mutex`（MinGW posix 线程模型下非递归）→ 助手再也拉不起来，`stop()` 永久阻塞。修法：拆出 `startLocked()`，调用方决定是否加锁。
2. **`Buffer.subarray` 破坏 species 语义**：prelude 里的 `Buffer` 子类构造器只接受 1 参，导致 `subarray` 走 `TypedArraySpeciesCreate` 时抛错。修法：补三参构造器 `constructor(x, offset, length){ super(x, offset, length); }`。
3. **MediaManager handler 竞争**：`stop()` 先清 handler 再停 helper，导致退出期间已投递的回调落到空 handler 或已释放对象。修法：调整顺序 + 回调持 `weak_ptr`。
4. **网络回调访问已析构 ScriptRuntime**：http 工作线程回调捕获裸指针，`shutdownHttp()` 超时 detach 后会解引用已销毁对象。修法：`ScriptRuntime` 改 `enable_shared_from_this`，回调持 `weak_ptr`，`lock()` 失败即放弃。
5. **`readBytes` 残留 QuickJS 异常**：入参不是 ArrayBuffer/TypedArray 时返回 false 但没消费异常，异常滞留 context，污染后续所有调用（表现为"某个文件操作失败后，后面 unrelated 的调用莫名报 TypeError"）。修法：失败分支就地 `JS_FreeValue(ctx, JS_GetException(ctx))`，并加 7 条针对性断言。
6. **助手"启动即崩"无限重启**：`startLocked()` 每次 spawn 成功都清 `failStreak_`，所以"能启动但立即无输出退出"永远累积不到 3 次，形成每 4s 一次无限重启（进程 churn + 日志刷屏 + 每轮向 JS 推一次状态）。修法：不在 spawn 成功时清零，健康性由"输出首行"复位。实测修前 `attempts=3 after6s=4`，修后 `attempts=3 after6s=3`。
7. **重定向常量误用**：`WINHTTP_OPTION_REDIRECT_POLICY` 传了 `WINHTTP_DISABLE_REDIRECTS`（值为 1，在该选项下等价于 ALWAYS），代码在"看起来禁止重定向"的地方实际一直在跟随。修法：显式写成 `WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS`，行为不变，消除误读。
8. **应用列表后台重扫的通知在首屏订阅前到达会丢（2026-12-24 夜修复）**：`apps-cache.json` 首帧命中后，后台重扫若发现列表变化会推 `apps-updated`。慢启动（系统代理关闭，首屏约 3s）时该事件在页面 `app.js` 完成异步启动链（注册 `onAppsUpdated`）之前就到达浏览器，`bridge.js` 的订阅表还是空的，事件被丢弃 → 新装/卸载的应用当次启动不生效。修法：把 `apps-updated` 纳入 `bridge.js` 的 `REPLAY_CHANNELS`（晚订阅时回放最后一次事件）。实测（隔离 userData + 过期缓存）：修复前日志有 `[apps] rescan changed: 1 → 150` 但渲染层回调不执行；修复后回调读到 150 条并补全 150 个图标。
9. **启动时多余的 lastPage 回写（2026-12-24 夜修复）**：渲染层 `lastSavedPage` 初值 -1，启动 `switchPage(min(cfg.lastPage, n-1))` 总会触发一次 `setSetting('lastPage', 0)`。正常使用无害，但会和刚发生的用户设置写入抢合批窗口，导致"混改后强杀"用例在慢启动下偶发把刚设的 `lastPage=3` 覆盖回 0。修法：用启动读到的值初始化 `lastSavedPage` 后再 `switchPage`，不再回写。修后 `settings_persist_test.ps1 -Case all` failures=0。
10. **两个测试脚本在 Windows PowerShell 5.1 下无法解析（2026-12-24 夜修复）**：`settings_persist_test.ps1`、`stability_run.ps1` 原为无 BOM 的 UTF-8，5.1 按 ANSI 读到全角标点直接语法错误；已补 UTF-8 BOM 并统一用法注释。`recovery_test.ps1`/`boot_frames.ps1` 的用法注释同步。
11. **直连态启动固定多等 2.1s + 网络层依赖系统代理（2026-12-25 重做）**：原实现 WebView2 走直连/跟随系统代理，系统代理关闭或端口未监听时 `nav_starting → nav_done` 恒约 2.13s；宿主 WinHTTP 用 `DEFAULT_PROXY` 也会跟随系统代理。重做：渲染层 CSP `connect-src 'none'` 彻底离线，天气/定位经 bridge 白名单交宿主；WebView2 固定 `--proxy-server=http://127.0.0.1:1`（不读系统代理），宿主 WinHTTP 改 `NO_PROXY` 直连。结果：系统代理开关无关，冷启动约 1.02s、DOM 一致、天气正常（§8.6）。检查更新为纯直连，失败静默返回 `ok:false`；应用不启动任何进程、不改系统代理。
12. **异常上报的空指针解引用与真实异常丢失（2026-12-25 修复）**：QuickJS 的 `JS_Call` 返回值 `JS_EXCEPTION` 只是标记，真实异常对象必须用 `JS_GetException` 取出。此前 4 处把标记本身交给 `reportException`，日志里永远只有 `?`，异常信息（message/stack）全丢。改为取真实异常对象后日志恢复成 `message | stack | val`。同时修掉 `reportException` 的两处隐患：`ctx_` 已释放时 `JS_FreeValue(ctx_, ex)` 内部会取 `ctx->rt` → 空指针解引用（改用 `JS_FreeValueRT(rt_, ex)`）；异常对象为空时 `JS_GetPropertyStr` 会在非对象上再抛一个 TypeError，把上下文搞脏（提前判空并单独记日志）。
13. **bridge.js 读不出来会把整个应用带走（2026-12-25 修复）**：桥接脚本读取失败一律按"安装目录不完整"弹框退出。但重建路径（浏览器进程崩溃后的重建）上同样的一次读失败（文件被占用 / 被安全软件隔离 / 正在被更新覆盖）会把正在运行的整个应用关掉，与"恢复机制不许把用户踢出应用"的设计相悖。修法：区分首次创建与重建 —— 首次创建仍提示后退出（安装确实不完整）；重建路径改为标记 `bridgeUnavailable_`、撤销本次重建、回到消息循环销毁半成品控件并露出宿主原生失败提示，等用户从托盘「重新启动界面」重试（重试走完整重建，才会重新读一次 bridge.js 并重新注入脚本）。
14. **宿主脚本缺失或初始化失败会静默进入消息循环（2026-12-25 修复）**：脚本文件读不出来时会提示并退出；但文件读到了、执行过程中抛异常时 `evalStr` 只记日志并按成功返回 → 启动入口 `__startHostApp` 根本不存在，程序照样进消息循环，窗口一直空白且没有任何提示。修法：新增 `ScriptRuntime::hasGlobalFunction()`，进入消息循环前显式自检启动入口，缺失即按启动失败提示退出；提示文案改为可读名称，并把完整文件路径写进日志。
15. **中文安装路径此前零测试覆盖（2026-12-25 补齐）**：窄字符 `fopen` / `CreateDirectoryA` 会把 UTF-8 路径按 ANSI 代码页解释，安装目录含中文时读不到 `js/bridge.js` 与宿主脚本。宿主脚本、桥接脚本已改为宽字符读法，日志路径保留 ANSI 读法（它对应的就是 ANSI API）。新增 `scripts/chinese_path_test.ps1`：把 `bin/` 复制到含中文的目录启动，断言进程不中途退出、主窗口可见、本次新增日志无读文件失败且出现 `[boot] nav_done`。
16. **退出时若仍有在途网络请求 → 进程停在断言框上（2026-12-25 修复）**：`httpGet` 把 promise 的 resolve 函数（`JSValue`）捕获进 C++ 回调，生命周期可能比 JS context 还长（请求还没回来用户就退出）。`ScriptRuntime::shutdown()` 先释放 context，而 `JS_FreeRuntime` 末尾的 `assert(list_empty(rt->gc_obj_list))` 发现还有外部引用 → 断言失败 → GUI 进程弹出断言框并停在那里，自动化看到的是"退不出去"（Windows 事件日志：异常码 `0x80000003`，故障模块 `ucrtbase.dll`）。触发条件是退出时仍有在途请求（渲染层首屏的天气/定位请求；实测启动后 3/4/5 秒内退出必现，7 秒后退出不复现）。修法：运行时新增"在途回调持有的 JSValue"登记表，关闭时（context 仍有效）统一释放，正常完成时由回调释放并摘除；`httpGet` 与 `helperRequest` 两处都改。修后同一复现脚本四个时点全部正常退出，日志可见 `[quit] runtime shutdown: releasing pending values n=1 → runtime freed → runtime shutdown done`。
17. **SMTC 播放状态语义错位：正在播放时反而不上报（2026-12-25 修复）**：`Windows.Media.MediaPlaybackStatus` 的枚举是 `Closed=0 Changing=1 Stopped=2 Playing=3 Paused=4`（Microsoft Learn），而 `native/helper/smtc.cpp` 按错位的数值判断 —— `fillState` 把 3（Playing）当成"无状态"直接放弃、把 4（Paused）当成 playing、还引用了不存在的 5；`pickSession` 只挑 `st==4` 的会话。于是**正在播放的会话既选不中、选中也判成无状态**，音乐卡片永远停在空态（宿主日志一直是 `[smtc] state false - -`）。同一处还发现：`pickSession` 的循环一旦选中就 break，后面 `GetAt` 取出的会话引用没人 `Release`，每轮轮询（500ms）泄漏一批引用。修法：状态值改成对着枚举的具名常量；会话选取改为"播放 > 暂停 > 停止/切换中"的优先级，并把落选会话全部释放；助手新增 `statusmap N` 自测钩子（与实际取值共用同一份映射），新增 `scripts/smtc_status_test.py` 断言 0..5 的映射（`SUMMARY smtc_status_failures=0`）。


---

## 11. 已知缺陷、风险与未覆盖

**第一优先（希望获得外部判断）**
1. **内存与启动两版对照（已实测）**：私有工作集 173.5MB vs 原版 172.2MB（无内存收益，工作集还高 30MB）；静态 CPU 1.19% vs 5.18%（此消彼长）。启动：2026-12-25 网络层重做后冷启动到窗口可见 1.006/1.017/1.020s（中位 1.017s，与系统代理状态无关，快于原版 Electron 的 1.94s）；本地首屏 DOM 一致（imgsTotal 32/imgsLoaded 31/homeCards 3/dpr 1），天气经宿主直连正常出城市与温度。网络不再依赖系统代理；检查更新纯直连、失败静默返回，不启动任何进程、不改系统代理（§6.7/§8.6）。性能主线冻结项不变：不再动控制器创建、显示时机与首屏生命周期。
2. **字体 24.3MB**：三个全字重 TTF 未做子集化。但 §8.6 已证明它不是启动瓶颈（加载耗时 17ms），因此它只是体积与安装包问题，不是性能问题。
3. **产物卫生**：`bin/scripts/net_input.txt`（调试遗留 12 字节）已清理；目前没有安装包/签名/自动更新安装链路（只有"检查更新"提示）。

**中优先（已知，暂缓）**
4. 快捷方式 `EnvironmentVariableDataBlock`（ExpString）未解析：实测 250 个开始菜单 .lnk 中 38 个拿不到目标路径；`launchTargetOf` 不走 pidl 兜底（pidl 兜底只存在于图标与启动路径）。已作为已知限制记录。
5. 窗口未调用 `WM_SETICON`：`WM_GETICON` 返回 0，任务栏/Alt+Tab 由 Shell 回退到 exe 内嵌图标（可提取到 40×40）。若要多尺寸清晰度需嵌入 .ico 资源。
6. **`ProcessFailed` 恢复已完成分级，残余风险如下**（原"浏览器进程退出直接 return"已在 §8.7 修复）：渲染崩溃重载（上限 2 次）、浏览器进程退出重建控件（上限 2 次 + gen 代次 + 事件去重）、Frame/GPU/Utility 只记录、关闭即失效，均已实测。剩余两点：① Frame 级故障因本 SDK 无 `get_FrameInfosForFailedProcess`，只能记录，无法针对性重载单个 Frame；② 达上限后的自助恢复只覆盖"用户看得到托盘"的场景，托盘被系统折叠（隐藏图标区）时用户可能找不到「重新启动界面」入口。
   - 已达上限的行为（本轮补完，`-Case gaveup` 实测）：WebView 控件确认销毁后宿主窗口仍存在，由 `WM_PAINT` 用纯 GDI 自绘静态提示（`界面恢复失败` + 指引），不依赖 WebView、渲染层 JS 或 IPC；窗口改尺寸、最小化/恢复后提示仍正常绘制。托盘菜单新增「重新启动界面」，点击后清 `gaveUp`、开新一轮自动恢复预算（手动重试**不消耗**自动次数），保留 generation 隔离与单实例约束；恢复过程中重复点击会被拒绝。
   - 恢复上限口径已定：**滑动 30 分钟窗口内最多 2 次自动恢复**（`rebuildStamps` 滑动窗口），不是进程生命周期累计 2 次。桌面常驻场景下"每次运行固定 N 次"会让长期运行中的偶发崩溃更快触顶；窗口滚动既抑制崩溃循环（窗口内第 3 次拒绝并锁存 `gaveUp`），又不会把几小时后的偶发故障算进同一笔账。参数保持 30 分钟 / 2 次不变，没有真实故障频率数据支持放宽。
7. **设置写入的时序（已改，已补测，2026-12-24 收敛）**：原实现是所有设置共用 150ms 防抖，唯一确定性缺陷是"改完设置、合批窗口内宿主被强杀 → 最后一次写入丢失"。现已改为分级落盘，并把"是否有未落盘数据"的判断从调度状态里拆出来：
   - **落盘分级**：`glass` / `glow` / `lyrics` / `showTimeWeather` / `fullscreen` 这类用户手动点的低频开关**变更即同步落盘**（序列化内存配置 → 写 `config.json.tmp` → `fs.renameSync` 原子替换，底层是 `MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH)`，写完才返回）；翻页、应用列表、布局仍走 150ms 合批。
   - **状态口径**：用 `dirty` 表示"内存存在尚未确认落盘的变更"，写失败置 true、写成功置 false。不能拿"还有没有合批定时器"当待写判据 —— `saveNow` 会先 `clearTimeout` 再同步写，这次写失败后定时器已经没了，但内存里其他变更（例如刚翻过的 `lastPage`）还在。
   - **失败后的两个兜底**：① 关键项写失败时，把被它取消掉的合批任务重新排队，否则一次关键项失败会连带丢掉另一项变更的唯一写入机会；② 退出前的 `flush()` 按 `dirty` 判断，不再按定时器存在与否判断 —— 原实现在"定时器已被取消且那次写失败"时会直接返回而不写盘，等于跳过最后一次落盘。
   - **失败对用户可见**：宿主把 `config.json` 里的内存值回滚到旧值并在返回值里带 `saved:false`，渲染层按宿主返回的权威值把开关弹回、弹一次「设置未保存，请重试」，同时记 `[settings] save failed key=...`。不允许"没写进磁盘"在界面上表现为"已保存"。
   - **实测**（`scripts/settings_persist_test.ps1`，9 个 case / 60 条断言，`-Case all` failures=0）：改完设置那一瞬强杀宿主，磁盘上已是新值；同一开关连切 4 次，最终值等于最后一次且每次都有独立写盘记录；负向对照（`MATE_VERIFY_FORCE_DEBOUNCE=1` 强制退回纯防抖）3/3 轮都丢；写入失败闭环（`config.json` 置只读，使 `MoveFileExW` 替换必失败）下磁盘保持旧值、宿主与页面均回滚、提示可见；非法入参（`lyrics=abc`）被拒绝且不产生任何写盘；`pending` 用例证明关键项写失败不会吞掉已排队的合批任务（重排发生在关键项失败之后，恢复可写后退出把 `lastPage=3` 写回）。该用例做过负向对照：把 `saveNow` / `flush` 退回旧实现后同用例 3 条断言失败，`lastPage` 最终仍为旧值 `0` —— 证明缺陷真实存在且用例能捕获。
   - **仍未覆盖**：跨进程同时写（本应用只有一个写者）；突然掉电 / 蓝屏（内容写入路径没有 `FlushFileBuffers`，`MOVEFILE_WRITE_THROUGH` 只保证重命名这一次操作的元数据落盘，不保证文件内容已刷入物理介质；进程被强杀不丢，掉电可能丢最后一次内容）；磁盘持续不可写时重排只尝试一次，之后依赖下一次任何写入或退出时的 `flush`，在磁盘仍不可写期间强杀进程仍会丢。
8. **首屏图标占位到真实图标的渐进替换（独立问题，未处理）**：窗口第一帧 182 个图标全为灰块占位，约 500ms 内补齐（骨架帧与稳定帧像素差 99.7%，900ms 后差 0）。已明确不作为启动可用性问题处理，也不通过延迟显示窗口掩盖；等故障恢复主线结束后再单独评估缓存/预加载/图标生成策略，届时需要独立 A/B 数据。
9. **取证脚本的两处已知瑕疵**：① 多帧取证在"首轮第二帧"偶发不落盘（`[verify] shot 1` 有日志但后续无抓图日志），不影响产品行为，也不影响已有结论的取证（每轮至少在第一帧取到数据）。本轮顺手修掉了真正的根因之一：`IDT_VERIFY_CAPTURE + 1` 与 `IDT_BOOT_SHOW_FALLBACK` 撞同一个定时器 ID，已把取证定时器区段挪到 `0x7210`。剩余偶发原因未定位。② 测试脚本存在一类"自我维持的假通过"，已修复：重启快照这类固定文件名的断言，若上一次运行的产物未被清理，`Test-Path` 轮询会立即命中旧文件 → 脚本判定验证完成 → 立即对刚启动的新实例发 `WM_MT_QUIT`（其窗口句柄复用了上一个实例的值）→ 新实例只活约 0.8s，从不产出新快照 → 下一次运行又读到同一个旧文件。**因此此前 `settings.survives.restart` 的"通过"不可信，本轮已重测**。修复三项：每次运行前按 case 前缀清空本 case 产物；等待前先删除目标文件，并以"文件时间晚于本次启动时刻"校验新鲜度，另加 `settings.restart.snap.fresh` 断言（同时检查新实例存活）；结束进程前用 `GetWindowThreadProcessId` 核对窗口归属 pid，只对本次进程发退出。修复后 `settings`、`settings-race` 与其余 6 个 case 全部重跑通过，证据文件时间戳均落在本次运行窗口内。本轮又用独立脚本 `settings_persist_test.ps1`（隔离 `SMOKE_USERDATA`、每次运行独立目录、启动前删除目标快照）单独复验了"退出重启后页面读回"，不再只依赖 recovery 脚本这一条链路，结论维持"已验证"。
10. WinHTTP 超时不是硬上限（配置 1500ms → 实测 3.8–5.0s）：只影响歌词/更新检查的等待感，不影响退出。
11. helper 放弃重启后不会自动"再武装"，要等用户下一次点播触发新 `start()`。helper 健康判据的"实例代际隔离"仍无 generation 机制：旧实例迟到的首行/`#id` 响应理论上可能干扰新实例的失败计数（当前靠 3 秒稳定期与首行判定，实测三阶段（正常重启/连续失败/FLAP）均符合预期）。

**低优先（明确不做）**
12. 日志与代码风格类问题；P3 级细节。

---

## 12. 待决策事项

1. 整树 490MB 是否可以按"WebView2 基线成本"接受并写进发布说明？
2. 字体是否做子集化/无损转 WOFF2（只影响体积，不影响启动，见 §8.6）？
3. ~~恢复上限的口径~~ **已定**：滑动 30 分钟窗口内最多 2 次自动恢复（§8.7），不是进程生命周期累计；窗口宽度与次数保持现状，目前没有真实故障频率数据支持调整。
4. ~~达上限后的产品动作~~ **已定**：不自动重启进程、不降级为只显示壁纸层；改为宿主原生 GDI 静态提示 + 托盘「重新启动界面」手动重试（§8.7、§11 第 6 条）。手动重试不消耗自动恢复次数。
5. ~~设置落盘时机~~ **已定**：关键开关变更即同步落盘（原子替换，失败可见并回滚界面），高频项保留 150ms 合批；"是否有未落盘数据"由 `dirty` 表达，退出前 `flush` 按它兜底，关键项写失败会把被取消的合批任务重新排队（§11 第 7 条）。
6. 快捷方式 38/250 缺口：先按"目标没解析出来 / 环境变量没展开 / 解析到但文件不存在 / 路径正常但启动失败 / 权限或其它"分类，再优先改用 Windows Shell Link 标准接口，不继续扩大自定义二进制解析器；若发布前未修完，发布说明必须把"无法解析目标"与"启动失败"分开写。
7. 是否补安装包（NSIS/MSIX）+ 代码签名 + 静默更新，还是继续"解压即用 + 检查更新提示"？
8. 首屏图标灰块→真实图标的约 500ms 渐进替换：已定**不用"延迟窗口显示"掩盖**，本轮也不动图标协议；后续评估走图标预加载、本地缓存还是图标生成策略，需要独立 A/B 数据（不并入启动优化）。

---

## 13. 我认为最需要外部视角的地方（请重点回答）

1. **内存结构**：面对"桌面常驻 + 需要 Web 渲染"的场景，490MB 整树占用是否属于合理区间？有没有在保持 WebView2 的前提下能显著降低占用的做法（生命周期、进程数、GPU 进程、`--disable-features` 类开关、按需创建/销毁）？
2. **渲染方案权衡**：把"静态且长期不动"的部分（壁纸层、Dock 图标网格）改为原生绘制、只把"交互密集"的部分留给 WebView2，这个拆分是否值得？边界应该画在哪里？
3. **脚本运行时边界**：自研 Node 兼容层目前只覆盖 `fs/path/https/os/crypto/electron` 最小面。这个"窄兼容"策略在长期维护上是更优，还是会在业务增长时变成隐性债？有没有第三条路（例如把宿主 JS 逐步下沉为 C++，只留业务胶水在 JS）？
4. **崩溃韧性**：对"桌面常驻组件"这类产品，WebView2 崩溃、helper 崩溃、GPU 进程崩溃分别应该有怎样的恢复策略与用户可见反馈？当前的"静默自动恢复 + 放弃重启只记日志"是否太沉默？
5. **体积与分发**：41.75MB（24.3MB 字体）在桌面美化类产品里算什么水平？应该优先压体积还是优先保证字形完整？
6. **架构红线**：在"不引入 Rust、不新增抽象层、保持现有 UI"的约束下，你认为当前 C++ 宿主 + QuickJS + WebView2 的分层有没有明显的结构性隐患（例如 UI 线程承载过多职责、宿主能力面过宽、跨层消息缺少背压/顺序保证）？
7. **测试策略**：当前测试是"真实运行时 + 最小打桩"的风格。要覆盖"崩溃恢复、长稳、渲染一致性"，还缺哪一类测试（例如 fuzz、注入、录制回放）才不至于过度投入？

---

## 14. 评测地基（2026-12-25 新增，自动化改进闭环）

- **入口**：`python evals/verify.py` —— 6 项独立检查：① 启动耗时 ② 窗口截图像素差（对 `evals/golden/*.png`）③ 常驻内存 ④ 正文文字对比度 ⑤ DPI 渲染（100/150/200 三档）⑥ 主题切换不闪白。全绿只打印 `ALL GREEN`、退出码 0；有失败则打印失败项（测量值 + 阈值）+ `git diff --stat` + 最近日志尾部 1500 字、退出码 1 —— 这段输出就是喂给模型的上下文。
- **阈值与口径**：`evals/criteria.yaml`；**基线帧**：`evals/golden/frame.png`。三者由人冻结，agent 不得修改（纪律见 `AGENTS.md`）。
- **闭环入口**：`run.ps1` —— 全绿打印"全绿，不调用模型"并退出 0；否则把 verify 输出 + `AGENTS.md` + `skills/SIM.md` 合并成 `context.txt` 并退出 1。
- **配套文档**：`PROBE.md`（侦察结论与每项降级理由）、`skills/SIM.md`（修复经验四行模板 + 被否决提案负面清单）。
- **基线（2026-12-25 实测）**：① 595ms / 阈值 550 FAIL、② 0.0% / 2.0% PASS、③ 39.2MB / 32MB FAIL、④ 7.51:1 / 8.0 FAIL、⑤ 0.0 / 0.05 PASS、⑥ 0 帧 / 0 PASS → **3 项不达标，作为后续改进目标**（阈值刻意略紧于现状）。
- **已知口径边界**（写在 `criteria.yaml` 与 `PROBE.md` 里，别当成硬指标）：② 的 golden 由当前构建生成、阈值按同构建自噪声标定；⑤ 用"窗口视口 = 设计舞台 100/150/200%"等效三档 DPI（改系统缩放需注销 + 改注册表，`WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS` 被应用自身 `--force-device-scale-factor=1` 覆盖、实测 dpr 恒为 1）；④ 按 CSS token 计算而非像素采样；③ 只含主进程工作集，不含 WebView2 子进程（整树约 170MB）。

---

## 附录 A：关键常量

| 项 | 值 |
|---|---|
| 窗口类名 | `MateTVDesktopWnd` |
| 宿主消息 | `WM_MT_TRAY=WM_APP+1`、`WM_MT_ACTIVATE=WM_APP+2`、`WM_MT_QUIT=WM_APP+3`、`WM_MT_WEBVIEW_REBUILD=WM_APP+4`、`WM_MT_WEBVIEW_RETRY=WM_APP+5`、`WM_MT_JS_PUMP=WM_APP+0x20` |
| JS 泵定时器 | `IDT_JS_TIMER=0x7101` |
| 取证定时器 | `IDT_VERIFY_CAPTURE=0x7210`（占用 +0..+3，必须与其它 ID 留间隔）、`IDT_VERIFY_EXIT=0x7209` |
| 启动兜底 | `IDT_BOOT_SHOW_FALLBACK=0x7203`，`kBootShowFallbackMs=3500` |
| 恢复上限 | 滑动 30 分钟窗口内最多 2 次自动恢复（浏览器进程重建 / 渲染进程重载各自计数，不按生命周期累计）；达上限绘制原生静态提示 + 托盘「重新启动界面」，手动重试不消耗自动次数 |
| 热键 | `Ctrl+Alt+M`(id 1, 显示+置底)、`Ctrl+Alt+H`(id 2, 最小化/还原)，均 `MOD_NOREPEAT` |
| 虚拟主机 | `matetv.local` |
| 自定义协议 | `matetv-wallpaper://`、`matetv-icon://` |
| 配置 | `%APPDATA%\mate-tv-desktop\config.json`（可被 `SMOKE_USERDATA` 重定向做隔离测试） |
| 日志 | `%LOCALAPPDATA%\MateTVDesktop\native-host.log`、`helper-crash.log` |
| WebView2 用户数据 | `%LOCALAPPDATA%\MateTVDesktop\webview2` |
| helper 重启退避 | 4000ms；放弃阈值 3 次连续无输出失败；watchdog tick 100ms |
| HTTP shutdown 上限 | 2000ms |

## 附录 B：常用命令

本机未安装 PowerShell 7，以下脚本均可直接用系统自带 Windows PowerShell 5.1 运行（脚本为 UTF-8 with BOM）。

```
python scripts/build.py                  # 构建 bin\MateTV.exe（[build] SUCCESS）
python scripts/nc_test.py [--rebuild]    # QuickJS + 兼容层 48 条断言
python scripts/host_test.py              # helper 崩溃/放弃重启 + 网络契约
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/gui_interaction_test.ps1   # 热键/托盘/置底/图标/渲染进程崩溃/退出
python scripts/wallpaper_test.py         # 壁纸链路像素对照
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/smoke_test.ps1        # 冒烟
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/chinese_path_test.ps1   # 中文安装路径启动回归
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/stability_run.ps1 -Seconds 120   # 常驻 + 进程树内存
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/crash_restart_test.ps1           # 端到端杀 helper
python scripts/png_diff.py a.png b.png [容差]       # 像素差异
python build/ab_test.py                  # 视觉 A/B（含自噪声基线）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/recovery_test.ps1 -Case browser        # 故障恢复：render/browser/browser-close/repeat/gpu/normal/settings/settings-race
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/recovery_test.ps1 -Case browser -WithMedia -MediaCmd toggle   # 恢复后播放状态与命令链路
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/recovery_test.ps1 -Case settings       # 设置写入→落盘→重建后读取→重启持久化
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/recovery_test.ps1 -Case gaveup          # 达上限：WebView 已销毁时原生提示 + 手动重试恢复
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/settings_persist_test.ps1 -Case all     # 关键开关落盘时序（改完即杀/混改/连切/负向对照/重启读回）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/recovery_test.ps1 -Case settings-race  # 连续快速切换 + 故障时保存
```

取证相关环境变量：`MATE_VERIFY_SHOTS="a.png@600;b.png@2500"`（相对导航完成，重建后自动另存 `*_rN`）、`MATE_VERIFY_SETTING_PROBE="lyrics=0,glow=0,lyrics=1"`（逗号分隔连发多条）、`MATE_VERIFY_MEDIA_CMD=toggle`、`MATE_RECOVERY_IGNORE_PROCESSFAILED=1`（屏蔽 ProcessFailed，实测环境事件单独驱动重建）。

## 附录 C：与原版 Electron 的关系

`D:\mate-tv-desktop\mate-tv-desktop` 是原版（Electron 45，v0.2.5，有 git，HEAD `c2551bf`），**它不是质量基准**：重写正是因为它不够好。原版只在三种场合被使用：
1. 功能拓扑参照（`main/*.js` 是能力清单，重写版必须"保留 / 改进 / 明确移除并说明理由"）；
2. 缺陷反查（原版已有的毛病作为反例，防止在重写版复现）；
3. 收益量化（体积、启动、常驻内存的三项硬指标对照）。

因此"重写版与原版像素一致"不是验收标准，甚至像素级一致反而是可疑信号。