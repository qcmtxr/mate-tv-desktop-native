# MateTV Desktop

Windows 桌面音乐与信息展示应用：C++20 / Win32 / WebView2 宿主 + QuickJS 宿主脚本 + 渲染层 ES Modules。

## 目录

- `renderer/`：页面、样式与渲染逻辑（`js/app.js` 为 UI 组装入口，`toast.js`、`drawer.js`、`cursor-glow.js` 已拆为独立模块）
- `origin_main/`：宿主业务模块（应用扫描、配置、歌词等，经 `scripts/prepare_js.py` 原生化生成到 `bin/js/modules/`）
- `src/`：Win32 宿主、QuickJS 运行时、桥接层；`native/helper/` 为 SMTC 原生助手
- `scripts/`：构建、同步、检查与测试脚本
- `evals/`：评测题目与基准（禁止修改）
- `bin/`：可运行构建产物；`renderer/` 改动必须先同步到 `bin/renderer/`

## 常用命令

```powershell
# 仅同步 UI 静态资源到 bin/renderer（纯前端改动）
Copy-Item renderer\js\app.js bin\renderer\js\app.js -Force

# 完整构建（C++20 + MinGW GCC14，默认编译器路径见 scripts/build.py）；
# 顺序：prepare_js.py 写 build/manifest-js.json → build.py 写 build/manifest-bin.json
py -3.11 -B scripts/build.py

# 打包绿色版 zip（打包前强制跑 scripts/check.py，源码/bin 未同步或指纹不符会直接中止）
py -3.11 -B scripts/package.py

# 评测（必须使用带 Pillow 的 Python 3.11；默认 python 3.13 没有 Pillow）
py -3.11 -B evals/verify.py

# PowerShell 包装入口（内部固定使用 py -3.11 -B，UTF-8 读取输出）
powershell -NoProfile -ExecutionPolicy Bypass -File run.ps1

# 零依赖自检：JS/Python 语法、HTML 重复 id、BOM、renderer 同步、构建指纹（宿主模块/C++/exe）、evals 是否被改
py -3.11 -B scripts/check.py

# 测试套件统一入口（11 个入口顺序执行，需先构建；--all 追加其余 recovery 用例 + GUI 交互）
py -3.11 -B scripts/run_tests.py
```

## 代码约定

- 不修改 `evals/` 下文件、不调阈值、不改 golden（只能人工 `--make-golden`）。
- 单次修复 diff < 80 行，只改与本次问题相关的文件；不做顺手重构、格式重排或依赖升级。
- 结论只写可测量结果（ms / MB / % / 对比度 / 像素差 / 文件行号），每个修复附验证证据。
- 新增/修改样式优先使用 `renderer/css/style.css` 里的 CSS 变量；弹层/输入控件补 `role="dialog"`、`aria-modal` 或 `aria-label`。
- `renderer/css/style.css` 当前全文件为 CRLF，与 `.gitattributes` 的 LF 约定不一致；不要为统一行尾做全文件转换（会产生 1504 行 diff），只在真实修改的选择器处增量处理。
- PowerShell 5.1 中文脚本（`scripts/*.ps1`、`run.ps1`）保留 UTF-8 BOM；JS/Python/HTML 保持无 BOM。
