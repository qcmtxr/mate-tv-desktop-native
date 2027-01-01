#include "window_manager.h"
#include "../common/protocol.h"

#include <shellapi.h>
#include <dwmapi.h>
#include <algorithm>
#include <set>

namespace mt {

namespace {

std::string processImageOf(HWND h) {
  DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
  if (!pid) return "";
  HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!hp) return "";
  wchar_t buf[1024]; DWORD len = 1024;
  std::string out;
  if (QueryFullProcessImageNameW(hp, 0, buf, &len)) out = wideToUtf8(std::wstring(buf, len));
  CloseHandle(hp);
  return out;
}

std::string canonLower(const std::string& p) {
  std::wstring w = toLowerW(utf8ToWide(p));
  while (!w.empty() && w.back() == L'\\') w.pop_back();
  return wideToUtf8(w);
}

std::string exeStem(const std::string& canonPath) {
  const size_t slash = canonPath.find_last_of('\\');
  std::string name = slash == std::string::npos ? canonPath : canonPath.substr(slash + 1);
  if (name.size() > 4 && name.compare(name.size() - 4, 4, ".exe") == 0) name.resize(name.size() - 4);
  return name;
}

struct WinEnumCtx {
  std::string wanted;
  bool relaxed = false;  // false=exe 精确匹配；true=同目录子树内同前缀的其它 exe（启动器桩 / 版本目录）
  bool hidden = false;   // false=只找可见窗口；true=只找已隐藏窗口（挂后台到托盘）
  HWND best = nullptr, first = nullptr;
  long long bestArea = 0;
};

BOOL CALLBACK enumWindowsCb(HWND h, LPARAM lp) {
  auto* ctx = (WinEnumCtx*)lp;
  if ((IsWindowVisible(h) != 0) == ctx->hidden) return TRUE;
  if (GetWindow(h, GW_OWNER)) return TRUE;
  wchar_t cls[256]{}; GetClassNameW(h, cls, 255);
  std::wstring c = toLowerW(cls);
  static const std::set<std::wstring> shellClasses = {
    L"progman", L"workerw", L"shell_traywnd", L"shell_sraywnd", L"shell_secondarytraywnd",
    L"thumbnaildevicehelperwnd", L"edgeuiinputtopwndclass", L"dummydwmlistenerwindow",
    L"xamlexplorerhostislandwindow", L"foregroundstaging", L"applicationmanager_desktopshellwindow"
  };
  if (shellClasses.count(c)) return TRUE;
  if (c == L"matetvdesktopwnd") return TRUE;
  std::string exe = processImageOf(h);
  if (exe.empty()) return TRUE;
  const std::string canon = canonLower(exe);
  if (!ctx->relaxed) {
    if (canon != ctx->wanted) return TRUE;
  } else {
    // 启动器桩兜底：快捷方式目标 exe 只负责拉起（如 WorkBuddy.lnk → WorkBuddy.exe →
    // versions\<ver>\WorkBuddy-app.exe），真正承载窗口的是同目录子树内同前缀的另一个 exe。
    // 必须与目标不同名（精确匹配已由 relax=false 那一轮负责），并排除盘符根。
    const size_t cut = ctx->wanted.find_last_of('\\');
    if (cut == std::string::npos || cut < 3 || canon == ctx->wanted) return TRUE;
    const std::string dir = ctx->wanted.substr(0, cut + 1);
    const std::string stem = exeStem(ctx->wanted);
    if (canon.compare(0, dir.size(), dir) != 0) return TRUE;
    if (exeStem(canon).compare(0, stem.size(), stem) != 0) return TRUE;
  }
  WINDOWPLACEMENT wp{}; wp.length = sizeof(wp);
  long long area = 0;
  if (GetWindowPlacement(h, &wp)) {
    RECT r = wp.rcNormalPosition;
    area = (long long)std::max(0L, r.right - r.left) * std::max(0L, r.bottom - r.top);
  }
  if (area > 0 && area < 10000) return TRUE;
  if (!ctx->first) ctx->first = h;
  if (GetWindowTextLengthW(h) > 0 && area > ctx->bestArea) { ctx->bestArea = area; ctx->best = h; }
  return TRUE;
}

} // namespace

WindowManager::~WindowManager() { destroy(); }

bool WindowManager::create(HINSTANCE inst, WNDPROC wndProc, const std::wstring& title) {
  inst_ = inst;
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = wndProc;
  wc.hInstance = inst;
  wc.lpszClassName = kWindowClassName;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = CreateSolidBrush(RGB(0x0b, 0x0b, 0x16));
  if (!RegisterClassExW(&wc)) {
    logLine("[window] RegisterClassEx failed");
    return false;
  }

  int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
  HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClassName, title.c_str(), WS_POPUP,
                              0, 0, sw, sh, nullptr, nullptr, inst, nullptr);
  if (!hwnd) {
    logLine("[window] CreateWindowEx failed");
    return false;
  }
  hwnd_ = hwnd;

  BOOL dontRound = TRUE;  // DWMWCP_DONOTROUND == 1
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &dontRound, sizeof(dontRound));

  MONITORINFO mi{sizeof(mi)};
  GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
  // 先定位但不显示：对齐原版 ready-to-show，等首次导航完成后由 WebViewHost 回调 show()
  // （开机自启时不再先闪深色空窗）。fillScreen/sendToBottom 对隐藏窗口只改变位置/尺寸。
  SetWindowPos(hwnd, HWND_BOTTOM, mi.rcMonitor.left, mi.rcMonitor.top,
               mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
               SWP_NOACTIVATE);
  return true;
}

void WindowManager::destroy() {
  if (hwnd_) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
}

void WindowManager::minimize() {
  if (hwnd_) ShowWindow(hwnd_, SW_MINIMIZE);
}

void WindowManager::restore(bool focus) {
  if (!hwnd_) return;
  ShowWindow(hwnd_, SW_RESTORE);
  SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, displayWidth(), displayHeight(),
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (focus) {
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
  } else {
    SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
  }
}

void WindowManager::show() { restore(false); }

void WindowManager::focus() {
  if (!hwnd_) return;
  SetForegroundWindow(hwnd_);
  SetFocus(hwnd_);
}

void WindowManager::sendToBottom() {
  if (!hwnd_) return;
  SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
}

void WindowManager::fillScreen() {
  if (!hwnd_) return;
  // 不带 SWP_SHOWWINDOW：窗口是否显示由首次导航完成回调统一决定
  SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, displayWidth(), displayHeight(),
               SWP_NOACTIVATE);
}

bool WindowManager::isMinimized() const { return hwnd_ && IsIconic(hwnd_) != 0; }
bool WindowManager::isVisible() const { return hwnd_ && IsWindowVisible(hwnd_) != 0; }
bool WindowManager::isFocused() const { return hwnd_ && GetForegroundWindow() == hwnd_; }

int WindowManager::displayWidth() const {
  MONITORINFO mi{sizeof(mi)};
  if (hwnd_ && GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi))
    return mi.rcMonitor.right - mi.rcMonitor.left;
  return GetSystemMetrics(SM_CXSCREEN);
}

int WindowManager::displayHeight() const {
  MONITORINFO mi{sizeof(mi)};
  if (hwnd_ && GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi))
    return mi.rcMonitor.bottom - mi.rcMonitor.top;
  return GetSystemMetrics(SM_CYSCREEN);
}

int WindowManager::workAreaHeight() const {
  MONITORINFO mi{sizeof(mi)};
  if (hwnd_ && GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi))
    return mi.rcWork.bottom - mi.rcWork.top;
  return GetSystemMetrics(SM_CYSCREEN);
}

bool WindowManager::activateRunningWindow(const std::string& exePath) {
  if (exePath.size() < 4 || exePath.substr(exePath.size() - 4) != ".exe") return false;
  const std::string wanted = canonLower(exePath);
  auto findHit = [&wanted](bool relaxed, bool hidden) {
    WinEnumCtx ctx{wanted, relaxed, hidden, nullptr, nullptr, 0};
    EnumWindows(enumWindowsCb, (LPARAM)&ctx);
    return ctx.best ? ctx.best : ctx.first;
  };
  HWND hit = findHit(false, false);
  if (!hit) hit = findHit(true, false);  // 启动器桩：同目录子树同前缀的其它 exe（最小化态）
  if (!hit) hit = findHit(true, true);   // 同一映射，但窗口已被隐藏到托盘
  if (!hit) return false;

  HWND fg0 = GetForegroundWindow();
  DWORD curTid = GetCurrentThreadId();
  DWORD fgTid = fg0 ? GetWindowThreadProcessId(fg0, nullptr) : 0;
  DWORD hitTid = GetWindowThreadProcessId(hit, nullptr);
  auto attach = [](DWORD a, DWORD b) { return (a && b && a != b) ? AttachThreadInput(a, b, TRUE) : FALSE; };
  bool a1 = attach(curTid, fgTid), a2 = attach(curTid, hitTid);
  if (IsIconic(hit)) ShowWindow(hit, SW_RESTORE);
  else if (!IsWindowVisible(hit)) ShowWindow(hit, SW_SHOW);
  BringWindowToTop(hit);
  SetForegroundWindow(hit);
  SetFocus(hit);
  if (a1) AttachThreadInput(curTid, fgTid, FALSE);
  if (a2) AttachThreadInput(curTid, hitTid, FALSE);
  if (GetForegroundWindow() != hit) { SwitchToThisWindow(hit, TRUE); SetForegroundWindow(hit); }
  return GetForegroundWindow() == hit;
}

bool WindowManager::registerHotkeys() {
  if (!hwnd_) return false;
  // MOD_NOREPEAT：按住不放不再连续触发（对齐原版 globalShortcut 的去重行为）
  bool ok = RegisterHotKey(hwnd_, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'M') != 0;
  if (!ok) logLine("[hotkey] failed to register Ctrl+Alt+M err=" + std::to_string(GetLastError()));
  bool ok2 = RegisterHotKey(hwnd_, 2, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'H') != 0;
  if (!ok2) logLine("[hotkey] failed to register Ctrl+Alt+H err=" + std::to_string(GetLastError()));
  return ok && ok2;
}

void WindowManager::unregisterHotkeys() {
  if (!hwnd_) return;
  UnregisterHotKey(hwnd_, 1);
  UnregisterHotKey(hwnd_, 2);
}

} // namespace mt
