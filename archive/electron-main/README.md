# Electron 版残留（不参与构建）

本目录的文件来自 Electron 版（v0.2.5）向 QuickJS 宿主移植时的中间状态，**不参与任何构建**，
也没有任何运行路径引用它们。

| 文件 | 说明 | 现在的真实现 |
|---|---|---|
| `main.js` | Electron 组合根。内部的 `require('./main/config')` 等路径在 `origin_main/` 改为平铺结构后已不存在，本身已不可运行 | `src/script_runtime/host_app/main_host.js`（`build.py` 拷到 `bin/js/main_host.js`） |
| `preload.js` | Electron 预加载脚本（contextIsolation + sandbox） | `src/bridge/web/bridge.js` + `src/bridge/webview_bridge.cpp` |
| `helper.js` | Electron 版媒体助手适配层 | `src/script_runtime/host_app/modules/helper.js`（`prepare_js.py` 的 OVERRIDES 覆盖） |
| `win32.js` | Electron 版窗口/托盘适配层 | `src/script_runtime/host_app/modules/win32.js`（同上） |

完整可运行的 Electron 原版在 `D:\mate-tv-desktop\mate-tv-desktop`（HEAD `c2551bf`），那才是行为与视觉对照的基准。

`archive/monolithic/` 是更早的单文件宿主实现，同样不参与构建。

## 为什么移到这里

原位置 `origin_main/` 看起来像"正在使用的源码"，而 `main.js` 里包含与 `main_host.js` 高度相似的业务编排
（包括已经过时的旧落盘逻辑），先后两次让审查把死代码当成了实现。实际入口与构建路径只有一条：

```
src/main.cpp  →  bin/js/main_host.js  ←  src/script_runtime/host_app/main_host.js
```

改设置持久化要动 `origin_main/config.js`（`prepare_js.py` 拷进 `bin/js/modules/`）和
`src/script_runtime/host_app/main_host.js`；改 `bin/` 下的副本无效，会在构建时被覆盖。