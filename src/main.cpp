// MateTV 桌面版 —— 进程入口与分层组合根。
//
// 分层（依赖方向自上而下，无循环）：
//   Web (renderer/)                页面与 UI
//   Bridge (src/bridge/)           WebView / QuickJS / Native 三方通信
//   Host (src/host/)               Windows 原生能力（Win32 + WebView2 + 助手进程）
//   ScriptRuntime (src/script_runtime/)  QuickJS + ModuleLoader + NodeCompatibility
//   Common (src/common/)           最小共享原语
//
// 本文件只负责"装配"：创建各层对象、注入依赖、启动与按序释放。
#include "common/common.h"
#include "common/fs_util.h"
#include "common/protocol.h"
#include "host/host_app.h"
#include "bridge/bridge.h"
#include "script_runtime/js_engine.h"
#include "script_runtime/module_loader.h"

#include <windows.h>
#include <shellapi.h>

using namespace mt;

namespace {

// 宿主端业务 JS 的加载顺序：先垫片（NodeCompatibility），再组合根。
const wchar_t* kPreludePath = L"\\js\\nodecompat\\prelude.js";
const wchar_t* kMainHostPath = L"\\js\\main_host.js";

// 以函数作用域求值宿主脚本，避免污染全局词法环境（与旧实现一致）。
// 必须按宽字符读文件：安装路径含中文时，fopen 的窄字符路径会被当成 ANSI 解释而打不开。
bool evalScriptFile(ScriptRuntime& runtime, const std::wstring& path) {
  std::string code;
  if (!readTextFile(path, code)) {
    logLine("[boot] missing file " + wideToUtf8(path));
    return false;
  }
  const std::string pathUtf8 = wideToUtf8(path);
  runtime.evalStr("(function(){\n" + code + "\n}).call(globalThis);\n//# sourceURL=" + pathUtf8, pathUtf8);
  return true;
}

std::string toForwardSlashes(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) out.push_back(c == '\\' ? '/' : c);
  return out;
}

} // namespace

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
  // 启动时间线零点（进程入口）。只为埋点与日志对齐，后续所有 [boot] 行都是相对它的毫秒数
  bootStartMs();
  logLine("[boot] process_entry +0ms");
  // 同步段埋点：这些点都在 runMessageLoop 之前，越晚结束，WebView2 的 Environment/Controller
  // 就绪回调就被派发得越晚（同一线程，没有消息循环就不会派发）
  auto bootMark = [](const char* name) {
    logLine(std::string("[boot] ") + name + " +" + std::to_string(nowMs() - bootStartMs()) + "ms");
  };
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
  if (auto fn = (SetDpiCtxFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))
    fn((HANDLE)(intptr_t)-4);  // PER_MONITOR_AWARE_V2

  // 单实例：已有实例则唤醒并退出
  HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\MateTVDesktopWin32HostMutex");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    HWND prev = FindWindowW(kWindowClassName, nullptr);
    if (prev) PostMessageW(prev, WM_MT_ACTIVATE, 0, 0);
    if (mutex) CloseHandle(mutex);
    return 0;
  }

  // 运行根目录 = 可执行文件所在目录（内含 renderer/ assets/ js/）
  wchar_t exeBuf[MAX_PATH]{};
  GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
  std::wstring exePath = exeBuf;
  size_t bs = exePath.find_last_of(L'\\');
  std::wstring appRootW = (bs == std::wstring::npos) ? L"." : exePath.substr(0, bs);
  std::string appRootUtf8 = wideToUtf8(appRootW);

  // ---- ScriptRuntime 层 ----
  // 由 shared_ptr 持有：异步回调（网络/助手）用 weak_ptr 判定运行时是否存活，
  // 避免退出后仍被工作线程解引用。
  auto runtimeOwner = std::make_shared<ScriptRuntime>();
  ScriptRuntime& runtime = *runtimeOwner;
  if (!runtime.init(appRootUtf8)) {
    logLine("[boot] script runtime init failed");
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    CoUninitialize();
    return 1;
  }
  ModuleLoader& modules = runtime.modules();
  bootMark("runtime_init_done");
  modules.registerBuiltin("fs", "fs.js");
  modules.registerBuiltin("path", "path.js");
  modules.registerBuiltin("os", "os.js");
  modules.registerBuiltin("crypto", "crypto.js");
  modules.registerBuiltin("electron", "electron.js");
  modules.registerBuiltin("https", "https.js");

  // ---- Host 层 ----
  HostApp host;

  // ---- Bridge 层 ----
  Bridge bridge(runtime, host);
  bridge.install();

  // 运行时与宿主的两个泵回调（Host 不直接依赖 QuickJS）
  host.setRuntimePumps([&runtime] { runtime.pumpFromMainThread(); },
                       [&runtime] { runtime.pumpTimers(); });

  runtime.setTaskPoster([&host] {
    HWND w = host.windowHandle();
    if (w) PostMessageW(w, WM_MT_JS_PUMP, 0, 0);
  });
  runtime.setTimerScheduler([&host](uint32_t delayMs) {
    HWND w = host.windowHandle();
    if (!w) return;
    if (delayMs == 0) KillTimer(w, IDT_JS_TIMER);
    else SetTimer(w, IDT_JS_TIMER, delayMs, nullptr);
  });

  if (!host.startup(hInst, appRootW, &bridge, &bridge.web())) {
    logLine("[boot] host startup failed");
    host.shutdown();
    runtime.shutdown();
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    CoUninitialize();
    return 1;
  }
  bootMark("host_startup_done");
  // 宿主脚本读不出来时界面必然不可用：提示后按启动失败退出，绝不静默进入消息循环
  auto failBoot = [&](const wchar_t* reason, const std::wstring& detail) -> int {
    logLine("[boot] cannot boot: " + wideToUtf8(reason) +
                       (detail.empty() ? "" : ": " + wideToUtf8(detail)));
    MessageBoxW(nullptr,
                (std::wstring(L"MateTV 启动失败：") + reason +
                 L"。\n请确认安装目录完整后重试。").c_str(),
                L"MateTV Desktop", MB_ICONERROR | MB_OK);
    bridge.detachWebView();
    host.shutdown();
    runtime.shutdown();
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    CoUninitialize();
    return 1;
  };
  // ---- 宿主端脚本：垫片 → 组合根 ----
  if (!evalScriptFile(runtime, appRootW + kPreludePath))
    return failBoot(L"无法读取宿主脚本（运行时垫片 prelude.js）", appRootW + kPreludePath);
  bootMark("prelude_done");
  runtime.evalStr("globalThis.__appRoot = \"" + toForwardSlashes(appRootUtf8) + "\";", "<boot>");
  if (!evalScriptFile(runtime, appRootW + kMainHostPath))
    return failBoot(L"无法读取宿主脚本（组合根 main_host.js）", appRootW + kMainHostPath);
  bootMark("mainhost_done");
  // 启动入口自检：脚本读到了但执行时抛异常时 evalStr 只记日志、不返回失败，
  // 若不检查就会静默进入消息循环 —— 窗口一直空白且没有任何提示。
  if (!runtime.hasGlobalFunction("__startHostApp"))
    return failBoot(L"宿主脚本未能正常初始化（缺少启动入口 __startHostApp）", L"");
  // 同步执行组合根：内部还有 preset 壁纸解码、全屏、scanApps、media.start 等同步初始化。
  // 这段时间消息循环未运行 → WebView2 的就绪回调无法派发（是 +24ms → +720ms 的主要嫌疑）
  bootMark("start_call_begin");
  runtime.callGlobal("__startHostApp", 0, nullptr);
  bootMark("start_call_end");

  // ---- 消息循环 ----
  host.runMessageLoop();

  // ---- 退出顺序：先通知宿主脚本收尾，再释放各层 ----
  logLine("[quit] message loop ended");
  runtime.callGlobal("__onShutdown", 0, nullptr);
  logLine("[quit] __onShutdown done");
  bridge.detachWebView();
  host.shutdown();
  logLine("[quit] host shutdown done");
  runtime.shutdown();
  logLine("[quit] runtime shutdown done");

  if (mutex) {
    ReleaseMutex(mutex);
    CloseHandle(mutex);
  }
  CoUninitialize();
  return 0;
}
