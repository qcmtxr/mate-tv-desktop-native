# skills/SIM.md —— 修复经验记录

每修完一个失败项，追加一条记录。格式固定四行，不许增删字段：

```
## <一句话标题>
问题：<一句话现象>｜证据：<测量值 / 日志文件:行号 / 截图路径>
改动：<文件:行数>（例：src/host/webview_host.cpp +12/-3）
预期 vs 实际：<预期数字> → <实际数字>（verify.py 的哪一项）
下次第一反应：<下次遇到同类现象，先看哪里/先跑什么>
```

---

## 示例（格式示范，非真实记录）

## <一句话标题>
问题：<一句话现象>｜证据：<测量值 / 日志文件:行号 / 截图路径>
改动：<文件:行数>（例：src/host/webview_host.cpp +12/-3）
预期 vs 实际：<预期数字> → <实际数字>（verify.py 的哪一项）
下次第一反应：<下次遇到同类现象，先看哪里/先跑什么>

---

## 顾问审查后修三处：异常上报所有权 / bridge.js 读失败语义 / 宿主脚本初始化自检

问题：顾问逐条核对未提交改动后判定 3 处要修（JS 异常对象所有权、bridge.js 读失败会退出整个应用、宿主脚本执行异常时静默进消息循环）｜证据：src/script_runtime/js_engine.cpp:245、src/host/webview_host.cpp:648、src/main.cpp:159
改动：src/script_runtime/js_engine.cpp +21/-2、src/host/webview_host.cpp +30/-6、src/host/webview_host.h +5/-2、src/main.cpp +25/-6
预期 vs 实际：预期三项按设计生效 → 实际 bridge.js 缺失时应用存活并画原生失败提示（scripts/bridge_missing_rebuild_test.ps1 failures=0）；宿主脚本缺失时提示可读文案 + 完整路径入日志并按启动失败退出
下次第一反应：改 JS 生命周期相关代码前先问"这个 JSValue 会不会活过 context"——用 scripts/bridge_missing_rebuild_test.ps1 + evals/verify.py 验。

---

## 退出时仍有在途网络请求 → QuickJS 断言失败，进程停在断言框

问题：退出时若仍有在途 HTTP 请求，GUI 进程弹断言框停住（自动化看到的是"退不出去"）｜证据：Windows 事件日志 异常码 0x80000003 / ucrtbase.dll；native-host.log 停在 "[quit] runtime shutdown: context freed"；复现脚本 build/hangdiag.ps1 启动后 3/4/5 秒退出必现、7 秒后不复现
改动：src/script_runtime/js_engine.cpp +40/-4、src/script_runtime/js_engine.h +19/-1、src/bridge/js_native_bridge.cpp +18/-5
预期 vs 实际：预期退出不再触发 assert → 实际同一复现脚本四个时点全部正常退出，日志出现 "runtime shutdown: runtime freed → runtime shutdown done"（evals/verify.py 六项检查每次启停都干净退出）
下次第一反应：遇到"退出卡住/弹框"先看 native-host.log 停在哪一行 + 事件日志异常码，再查"退出时还有没有没释放的引用"，最后才怀疑死锁。

-----

## 首启无条件全拷 5 张壁纸（~10MB），启动同步段白付 20~40ms

问题：installPresetWallpapers() 每次启动都把 5 张预设壁纸全拷一遍，而启动只需要默认那一张｜证据：native-host.log 宿主埋点 host_presets_done 冷启 +22/+28/+42ms；其余 4 张（~7.4MB）在用户打开壁纸列表前根本用不到
改动：src/script_runtime/host_app/main_host.js +19/-6（启动只拷默认那张，其余交给 ensurePresetWallpapers()，在"列出壁纸/选中壁纸"时按需补齐）
预期 vs 实际：预期 host_presets_done 降到 10ms 内 → 实际 +11/+7/+8/+8ms（4 次实测）；端到端 nav_done 变化 <30ms，落在本机 ±90ms 噪声带内分辨不出（n=9 样本 595~801ms）
下次第一反应：改启动路径先看 native-host.log 的 host_* 分段埋点，别只看端到端数字——端到端噪声 ±90ms，小改动必须用分段埋点验。

---

## SMTC 播放状态语义错位：正在播放时反而不上报

问题：宿主日志里 `[smtc] state false - -` 一直不变，音乐卡片永远空态｜证据：`Windows.Media.MediaPlaybackStatus` 枚举为 Closed=0 Changing=1 Stopped=2 `Playing=3` `Paused=4`（Microsoft Learn），而 `native/helper/smtc.cpp` 的 `fillState` 把 3 当成"无状态"直接放弃、把 4 当成 playing、还引用了不存在的 5；`pickSession` 只挑 `st==4`
改动：native/helper/smtc.cpp +42/-24（状态值改具名常量、会话选取改优先级并释放落选会话）、native/helper/smtc.h +2、native/helper/main.cpp +6（statusmap 自测钩子）、scripts/smtc_status_test.py（新增）
预期 vs 实际：预期 3→playing / 4→paused → 实际 `python scripts/smtc_status_test.py` 六条断言全过（SUMMARY smtc_status_failures=0）
下次第一反应：看到"状态永远不变/永远空态"，先把状态枚举对着官方文档核一遍数值——手写 WinRT 枚举最常见的错就是整体偏移一位。

---

## 被否决提案（负面清单）

> 记录"看起来该做、但被否决"的方案，避免以后重复讨论。
> 每条写：提案 → 否决理由 → 谁否决的。

- **把应用扫描（scanApps）挪出启动关键路径**（2026-12-25 否决）：想法是冷启同步段里 scanApps 占 177~304ms，挪走能把 nav_done 压到 550ms 以下。实测否证：热缓存下 scanApps 从 233ms 降到 16ms（宿主少干 113ms），nav_done 反而从 695ms 变成 761ms——挪走的工作只是挪到了别处，还和 WebView2 首屏抢资源；而且 get-apps 处理器本来就会在渲染层请求时同步触发扫描（apps.js:326），渲染层启动期请求就等于把扫描搬回关键路径。要真省时间只能把扫描 I/O 挪到工作线程（C++ 改造，超 80 行 diff），不做。
- **把图标提取（extractIcons）延后到首屏之后**（2026-12-25 否决）：延后能减少与 WebView2 首屏导航的竞争，但代价是图标填充（web_full）明显变晚，而评测里没有"图标就绪时间"这一项——等于用一个没被测量的指标换一个有被测量的指标，属于自证式优化，不做。
- **把渲染层的 await wallpaperDecoded() 去掉**（2026-12-25 否决）：实测首帧（web_skeleton）比 nav_done 晚 ~1.1s，卡点是等壁纸解码 + 两帧 rAF；去掉等待能提前首帧，但会出现"壁纸迟到弹出"的观感问题，且 ⑥（主题切换不闪白）正是防这类视觉回归的检查项，缺覆盖的改动不碰。
