# PROBE.md —— MateTV Desktop 评测地基侦察结论

> 生成时间：2026-12-25（Windows 11 / 26100，Windows PowerShell 5.1，无 PowerShell 7）
> 全部结论均来自本机实际读取与执行；判断不了的写"未知"并给出替代方案。

## 1. 技术栈

| 项 | 结论 | 证据 |
|---|---|---|
| 语言/运行时 | C++20（MinGW-w64 GCC）+ QuickJS（JS 运行时）+ WebView2（渲染）+ Win32 | `src/main.cpp:1-16`（分层注释）、`scripts/build.py:1-12` |
| 分层 | Common → ScriptRuntime → Host → Bridge → Web | `src/main.cpp:4-16` |
| 前端 | 纯 HTML/CSS/JS（无框架），渲染层离线（CSP `connect-src 'none'`） | `renderer/index.html`、`src/host/webview_host.cpp:63-68` |
| 第三方 | QuickJS（`third_party/quickjs`）、WebView2 SDK（`third_party/webview2`） | 目录存在 |

## 2. 构建

| 项 | 结论 | 证据 |
|---|---|---|
| 构建命令 | `python scripts/build.py`（先编译 QuickJS/助手/宿主，再 stage 到 `bin/`） | `scripts/build.py:88-118` |
| 编译器 | MinGW-w64 GCC，优先 `..\.toolchain\mingw64\bin`（本机命中），否则 `D:\mingw64\bin` | `scripts/build.py:35-44` |
| 可执行文件 | `bin\MateTV.exe`（-mwindows，静态链接） | `scripts/build.py:113-121` |
| 构建耗时 | 全量约 2.5–3 分钟（本机实测，14 个编译单元） | 实测 |
| 注意事项 | 构建会重跑 `scripts/prepare_js.py` 重新生成 `bin/js/modules` | `scripts/build.py:88` |

## 3. 启动

| 项 | 结论 | 证据 |
|---|---|---|
| 启动方式 | `bin\MateTV.exe`（工作目录必须是 `bin`，脚本、renderer、assets 都在那儿）；仓库根另有 `启动原生版.bat` | `scripts/smoke_test.ps1:50-52` |
| 单实例 | 全局互斥体 `Local\MateTVDesktopWin32HostMutex`，第二个实例唤醒旧实例后退出 | `src/main.cpp:66-72` |
| 窗口类名 | `MateTVDesktopWnd`（`FindWindowW("MateTVDesktopWnd", NULL)` 可定位） | `src/common/protocol.h:27` |
| 退出方式 | `PostMessageW(hwnd, 0x8003 / WM_MT_QUIT)`；`WM_CLOSE` 是最小化到托盘，不是退出 | `src/common/protocol.h:12`、`scripts/recovery_test.ps1:60-77` |
| 隔离运行 | `SMOKE_TEST=1` 走 mock；`SMOKE_USERDATA=<dir>` 重定向配置目录 | `origin_main/config.js:136-141` |
| 缓存副作用 | 同一个 userData 里有 **应用列表缓存**（apps-cache.json）与 **图标缓存**（icon-cache-v*）：全新目录 = 每次全量扫描（~230ms）+ 重提 150 个图标（~2.5s，机器慢时更久）。评测必须用**持久化** userData 才测得到真实回头客路径 | `origin_main/apps.js:221-237,330-334` |
| DPI 感知 | `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`；WebView2 固定 `--force-device-scale-factor=1` | `src/main.cpp:63-64`、`src/host/webview_host.cpp:83` |

## 4. 截图

| 项 | 结论 | 证据 |
|---|---|---|
| **首选：应用自带抓帧钩子** | 设 `MATE_VERIFY_SHOTS="<png路径>@<相对导航完成毫秒>"`，应用用 `CapturePreview` 写 PNG，DOM 快照写到同路径 `.json`。不受遮挡/置底影响 | `src/host/webview_host.cpp:982-1000`、`scripts/recovery_test.ps1:221` |
| 备选：屏幕抓取 | `CopyFromScreen`（会被置底/遮挡影响） | `scripts/recovery_test.ps1:88-102` |
| 备选：PrintWindow | 渲染进程已死时唯一可用（自绘原生提示） | `scripts/recovery_test.ps1:105-122` |
| 现成工具 | `scripts/png_diff.py`（纯 Python 比像素）、`scripts/png_probe.py`（画面分类）、`scripts/png_thumb.py` | 文件存在 |
| 已知瑕疵 | 多帧取证"首轮第二帧"偶发不落盘 → 评测脚本一次只取一帧 | `docs/MateTV-项目汇报-给GPT.md` §11.9 |
| DOM 快照格式 | 抓帧同时写 `<截图路径>.json`，内容是 **JSON 字符串里再套 JSON**（要解两次），字段含 `dpr / inner / firstCardRect / settings / music` | `build/evals/current.png.json` |
| 脚本进程的 DPI | 本机显示缩放 125%；不声明 DPI-aware 的脚本调 `SetWindowPos` 会被系统虚拟化放大 1.25 倍（请求 1536 得到 1920 物理像素）→ 评测只比对相对比例 | 本机实测 |

## 5. 现成测试框架

| 项 | 结论 | 证据 |
|---|---|---|
| 脚本层 | `scripts/smoke_test.ps1`（冒烟）、`recovery_test.ps1`（8 个故障恢复 case）、`settings_persist_test.ps1`（落盘时序）、`gui_interaction_test.ps1`、`stability_run.ps1`、`crash_restart_test.ps1` | 目录 |
| 原生层 | `scripts/host_test.py`（编译 `scripts/host_test/*.cpp`：recovery_policy 89 断言 + helper 重启 + 网络契约）、`scripts/nc_test.py`（QuickJS 兼容层断言） | 文件 |
| 像素层 | `scripts/wallpaper_test.py`、`scripts/png_diff.py`、`scripts/png_probe.py` | 文件 |
| 媒体层 | `scripts/smtc_status_test.py`（断言播放状态数值 → 状态名的映射，不需要真有媒体在播放；助手侧有 `statusmap N` 自测钩子） | 文件 |
| 对照测量 | `evals/ab_test.py`（A/B 独立取样 + 自噪声基线，判定"改动是否真的有效"）；启动耗时这类端到端指标噪声 ±90ms，必须用它而不是同会话前后比 | `evals/ab_test.py` |
| 运行约束 | 脚本为 UTF-8 with BOM（PS 5.1 需要）；测试脚本必须串行（单实例互斥体） | `scripts/settings_persist_test.ps1:1-3` |

## 6. 日志

| 项 | 结论 | 证据 |
|---|---|---|
| 主日志 | `%LOCALAPPDATA%\MateTVDesktop\native-host.log`（追加写，每行 `[时:分:秒.毫秒] [tag] 内容`） | `src/common/common.h:73-95` |
| 助手日志 | `%LOCALAPPDATA%\MateTVDesktop\helper-crash.log` | `docs/...§附录A` |
| 启动埋点 | `[boot] <name> +Nms`（进程入口为 0 点）：`process_entry / runtime_init_done / window_create / host_startup_done / prelude_done / mainhost_done / env_ready / controller_ready / nav_starting / nav_done / show_nav / web_skeleton / web_interactive / web_full` | `src/host/webview_host.cpp:953-960`、`src/main.cpp:56-60` |
| 恢复埋点 | `[recovery] <事件> gen=N t=+Nms` | `src/host/webview_host.cpp:834-836` |

## 7. 主题与配色（供对比度/主题检查）

| 项 | 结论 | 证据 |
|---|---|---|
| 主题机制 | 没有独立主题开关；主题随壁纸明暗自适应：浅壁纸加 `body.wall-light` 切墨色 | `renderer/js/app.js:24-28`、`renderer/css/style.css:52-56` |
| 正文色 | `--text-primary:#292929`、`--text-secondary:#474747`、`--text-muted:#858585` | `renderer/css/style.css:36-38` |
| 面板文字 | `--panel-ink:rgba(255,255,255,.96)`（暗壁纸白字） | `renderer/css/style.css:53` |
| 玻璃底 | `--glass-light-bg:rgba(250,250,248,.26)`（26% 奶白 + 背景混合） | `renderer/css/style.css:32` |

## 8. 未知项（不要猜）

| 项 | 状态 | 替代方案 |
|---|---|---|
| 界面是否有"主题切换"入口 | **未知**：配置键里只有 glass/glow/fullscreen/lyrics/showTimeWeather，没有 theme | 评测里把"主题切换"降级为"壁纸明暗 → 主题切换"，用隔离配置写入浅色壁纸触发 |
| 系统级 DPI 缩放三档 | **未知**：改缩放要注销登录 + 改注册表 PerMonitorSettings | 用 WebView2 官方环境变量 `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS` 注入 `--force-device-scale-factor` 模拟 1 / 1.5 / 2 三档 |
| 安装包 / 签名 / 自动更新 | 不存在（本项目只有"检查更新"提示） | 不测 |
| CI | 仓库内无 CI 配置 | 本地脚本即 CI |

## 9. 评测工具自身踩过的坑（别再踩第二遍）

| 坑 | 现象 | 结论 |
|---|---|---|
| **抓帧目标文件是上一轮的** | `wait_file` 立刻命中旧帧 → 拿到的是陈旧画面，还把应用提前退出（0.6s 就 quit） | 抓帧前必须先删目标 PNG/JSON（同源教训见 docs §11.9 的"自我维持的假通过"） |
| **抓帧与图标提取赛跑** | 同一构建两次抓帧差 **1.48%**，差异集中在图标网格（12×8 网格里 4 个格子差 22%/32%/49%/17%） | 抓帧推迟到 nav_done+3500ms，并以日志里的 `[boot-render] full`（图标已就绪）作状态守卫，不满足就加长延迟重抓 |
| **每次用全新 userData** | 应用列表缓存 + 图标缓存永远不命中 → 每次全量扫描(~230ms) + 重提 150 图标(~2.5s，机器慢时更久) | 评测用**持久化** userData（`build/evals/ud`）→ 测的是真实回头客路径；首次运行偏慢属冷缓存 |
| **端到端时间类指标噪声 ±70~90ms** | 同构建两次"前后比"能得出相反结论 | 判定改动有效性必须用 `evals/ab_test.py`（两组独立取样 + 自噪声基线） |
| **单实例互斥体** | 残留实例的窗口会被 `FindWindowW` 当成自己刚启动的窗口 | 每次启动前清残留，并核对 `GetWindowThreadProcessId` == 本次 pid |

## 10. 运行前提

- 单实例互斥体：任何时刻只能有一个 MateTV 实例（测试必须串行、跑前先杀残留）。
- 端口 `127.0.0.1:1` 是 WebView2 故意指向的死代理（用于绕开直连首屏多等 2.1s），不是 bug。
- 退出路径曾因 QuickJS 断言在"仍有在途网络请求"时弹断言框（本次已修，见 §10 第 16 条）；评测脚本一律用 `WM_MT_QUIT` 正常退出并等 15s。
- 断言在发布构建里是**开着**的（构建没加 `-DNDEBUG`）：任何不变量被破坏都会在退出时弹断言框并停住进程，自动化会看到"退不出去"。评测脚本每项都等进程真正退出，异常会被记成该项测量失败。
