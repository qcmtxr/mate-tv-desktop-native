#include "host_app.h"
#include "../bridge/webview_bridge.h"
#include "../common/protocol.h"

namespace mt {

namespace {
// 单实例宿主：窗口过程需要回到 HostApp 实例
HostApp* g_hostApp = nullptr;
} // namespace

HostApp::~HostApp() { shutdown(); }

// ==================== 启动 / 关闭 ====================

bool HostApp::startup(HINSTANCE inst, const std::wstring& appRootW, HostEventSink* sink,
                      WebViewBridge* webBridge) {
  sink_ = sink;
  webBridge_ = webBridge;
  appRootW_ = appRootW;
  appRootUtf8_ = wideToUtf8(appRootW);
  g_hostApp = this;

  if (!window_.create(inst, &HostApp::WndProc, L"MateTV Desktop")) {
    logLine("[host] window creation failed");
    return false;
  }
  logLine("[boot] window_create +" + std::to_string(nowMs() - bootStartMs()) + "ms");

  system_.setOwnerWindow(window_.hwnd());

  tray_.setClickHandler([this](const char* which) { emit("tray", which ? which : ""); });
  tray_.create(window_.hwnd(), appRootW_);

  window_.registerHotkeys();

  helper_.setAppRoot(appRootW_);
  media_.setHelper(&helper_);
  media_.setEventSink(sink_);

  webview_.setQuitHandler([this] { quitApp(); });
  // 恢复达到重试上限：界面已经不可用，必须让用户明确知道需要重启，而不是留一个死界面
  webview_.setRecoveryGaveUpHandler([this] {
    tray_.notify(L"MateTV 界面已停止",
                 L"界面进程反复异常退出，已停止自动恢复。请右键托盘图标退出后重新启动应用。");
  });
  // 首次导航完成后铺屏 + 沉底 + 显示（对齐原版 ready-to-show 时序）
  webview_.setFirstShowHandler([this] {
    window_.fillScreen();
    window_.sendToBottom();
    window_.show();
  });
  if (!webview_.create(window_.hwnd(), appRootW_, webBridge_)) {
    logLine("[host] webview creation failed");
    return false;
  }
  return true;
}

void HostApp::shutdown() {
  // 释放顺序：Bridge 通道 → WebView2 → HTTP 工作线程 → 助手进程 → 托盘 → 窗口
  if (sink_) sink_->releaseWebChannel();
  webview_.close();
  system_.shutdownHttp();
  media_.setHelper(nullptr);
  helper_.stop();
  tray_.destroy();
  window_.unregisterHotkeys();
  window_.destroy();
  if (g_hostApp == this) g_hostApp = nullptr;
}

int HostApp::runMessageLoop() {
  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}

// ==================== 窗口消息 ====================

LRESULT CALLBACK HostApp::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (g_hostApp) return g_hostApp->handleMessage(hwnd, msg, wp, lp);
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT HostApp::handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  // explorer 重启后系统广播 "TaskbarCreated"：托盘图标必须重新添加（原版 Electron 自带此行为）
  static const UINT wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  if (msg == wmTaskbarCreated && hwnd == window_.hwnd()) {
    tray_.recreate();
    return 0;
  }
  switch (msg) {
    case WM_ERASEBKGND:
      return 1;

    case WM_TIMER:
      if (wp == IDT_JS_TIMER) {
        if (pumpTimers_) pumpTimers_();
        return 0;
      }
      if (webview_.handleVerifyTimer(wp)) return 0;
      return 0;

    case WM_MT_JS_PUMP:
      if (pumpTasks_) pumpTasks_();
      return 0;

    case WM_MT_WEBVIEW_REBUILD:
      // 浏览器进程退出后的重建：不在 COM 事件回调里做，回到消息循环执行
      webview_.performRebuild();
      return 0;

    case WM_SIZE:
      webview_.updateBounds();
      return 0;

    case WM_SETFOCUS:
    case WM_KILLFOCUS: {
      // 桌面窗口始终位于最底层：获得/失去焦点立即下沉
      SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
      emit("window", msg == WM_SETFOCUS ? "focus" : "blur");
      return 0;
    }

    case WM_CLOSE:
      if (!quitting_) {
        window_.minimize();
        return 0;
      }
      DestroyWindow(hwnd);
      return 0;

    case WM_DESTROY:
      if (!quitMessagePosted_) {
        quitMessagePosted_ = true;
        PostQuitMessage(0);
      }
      return 0;

    case WM_HOTKEY: {
      char buf[32];
      snprintf(buf, sizeof(buf), "%u", (unsigned)wp);
      emit("hotkey", buf);
      return 0;
    }

    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
      emit("window", "display-change");
      return 0;

    case WM_POWERBROADCAST:
      if (wp == PBT_APMRESUMEAUTOMATIC) emit("window", "resume");
      return TRUE;

    case WM_MT_TRAY:
      tray_.handleCallback(lp);
      return 0;

    case WM_MT_ACTIVATE:
      // 第二实例：恢复到前台
      window_.restore(false);
      emit("window", "show");
      return 0;

    case WM_QUERYENDSESSION:
      // 关机/注销：允许会话结束（原版 Electron 自动响应）
      return TRUE;

    case WM_ENDSESSION:
      // 会话确实要结束：走统一退出路径（还原任务栏状态 + flush 配置 + 停助手进程）
      if (wp) quitApp();
      return 0;

    case WM_MT_QUIT:
      // 退出：按依赖倒序释放原生资源
      logLine("[quit] WM_MT_QUIT: begin teardown");
      window_.unregisterHotkeys();
      tray_.destroy();
      if (sink_) sink_->releaseWebChannel();
      logLine("[quit] web channel released, closing webview");
      webview_.close();
      logLine("[quit] webview closed, posting quit");
      PostQuitMessage(0);
      DestroyWindow(hwnd);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void HostApp::emit(const char* name, const std::string& payload) {
  if (sink_) sink_->onHostEvent(name, payload);
}

// ==================== HostServices：应用 ====================

void HostApp::quitApp() {
  if (quitting_) return;
  quitting_ = true;
  // 退出请求统一投递到消息循环：WebView2 拆除不能在 WebView2 回调内部进行
  // （会导致事件处理器在自身回调中被释放）。
  PostMessageW(window_.hwnd(), WM_MT_QUIT, 0, 0);
}

// ==================== HostServices：窗口 ====================

void HostApp::minimizeWindow() { window_.minimize(); }

void HostApp::onBootStage(const std::string& stage) { webview_.onBootStage(stage); }

void HostApp::restoreWindow(bool focus) {
  window_.restore(focus);
  emit("window", "show");
}

void HostApp::showWindow() { window_.show(); emit("window", "show"); }

void HostApp::focusWindow() { window_.focus(); }

void HostApp::sendWindowToBottom() { window_.sendToBottom(); }

void HostApp::fillScreen() { window_.fillScreen(); }

bool HostApp::isWindowMinimized() const { return window_.isMinimized(); }
bool HostApp::isWindowVisible() const { return window_.isVisible(); }
bool HostApp::isWindowFocused() const { return window_.isFocused(); }
int HostApp::displayWidth() const { return window_.displayWidth(); }
int HostApp::displayHeight() const { return window_.displayHeight(); }
int HostApp::workAreaHeight() const { return window_.workAreaHeight(); }

bool HostApp::activateRunningWindow(const std::string& exePath) {
  return window_.activateRunningWindow(exePath);
}

// ==================== HostServices：托盘 ====================

int HostApp::showTrayPopup(const std::vector<TrayMenuItem>& items) { return tray_.showPopup(items); }

// ==================== HostServices：系统 ====================

std::string HostApp::getEnvVar(const std::string& name) const { return system_.getEnvVar(name); }
std::string HostApp::hostname() const { return system_.hostname(); }
std::string HostApp::username() const { return system_.username(); }

bool HostApp::fsExists(const std::wstring& path) const { return system_.fsExists(path); }
bool HostApp::fsRead(const std::wstring& path, std::vector<uint8_t>& out) { return system_.fsRead(path, out); }
bool HostApp::fsReadUtf8(const std::wstring& path, std::string& out) { return system_.fsReadUtf8(path, out); }
bool HostApp::fsWrite(const std::wstring& path, const uint8_t* data, size_t len) { return system_.fsWrite(path, data, len); }
bool HostApp::fsStat(const std::wstring& path, FileStat& out) const { return system_.fsStat(path, out); }
std::vector<DirEntry> HostApp::fsReaddir(const std::wstring& path) { return system_.fsReaddir(path); }
bool HostApp::fsMkdirp(const std::wstring& path) { return system_.fsMkdirp(path); }
bool HostApp::fsRename(const std::wstring& from, const std::wstring& to) { return system_.fsRename(from, to); }
bool HostApp::fsRemove(const std::wstring& path) { return system_.fsRemove(path); }
bool HostApp::fsCopy(const std::wstring& from, const std::wstring& to) { return system_.fsCopy(from, to); }
bool HostApp::fsRealpath(const std::wstring& path, std::string& out) { return system_.fsRealpath(path, out); }
bool HostApp::fsReadlink(const std::wstring& path, std::string& out) { return system_.fsReadlink(path, out); }

bool HostApp::regGetValue(int64_t root, const std::wstring& sub, const std::wstring& value, std::string& out) {
  return system_.regGetValue(root, sub, value, out);
}

std::vector<std::string> HostApp::regEnumSubKeys(int64_t root, const std::wstring& sub, int maxCount) {
  return system_.regEnumSubKeys(root, sub, maxCount);
}

std::string HostApp::ansiToUtf8(const std::vector<uint8_t>& bytes) { return system_.ansiToUtf8(bytes); }
std::wstring HostApp::expandEnv(const std::wstring& in) { return system_.expandEnv(in); }
bool HostApp::folderPath(int csidl, std::wstring& out) { return system_.folderPath(csidl, out); }
bool HostApp::pidlToPath(const std::vector<uint8_t>& pidl, std::wstring& out) { return system_.pidlToPath(pidl, out); }

bool HostApp::iconPngFor(const std::wstring& file, int index, std::vector<uint8_t>& out) {
  return system_.iconPngFor(file, index, out);
}
bool HostApp::shellIconLocation(const std::wstring& path, std::wstring& outPath, int& outIndex) {
  return system_.shellIconLocation(path, outPath, outIndex);
}
bool HostApp::shellIconPng(const std::wstring& path, bool small, std::vector<uint8_t>& out) {
  return system_.shellIconPng(path, small, out);
}
bool HostApp::pngEncode(int w, int h, const std::vector<uint8_t>& rgba, std::vector<uint8_t>& out) {
  return system_.pngEncode(w, h, rgba, out);
}
std::string HostApp::md5Hex(const std::string& in) { return system_.md5Hex(in); }

uint32_t HostApp::appBarGetState() { return system_.appBarGetState(); }
void HostApp::appBarSetState(uint32_t state) { system_.appBarSetState(state); }
void HostApp::ensureTaskbarVisible() { system_.ensureTaskbarVisible(); }

bool HostApp::shellOpen(const std::wstring& target) { return system_.shellOpen(target); }
void HostApp::openMusicFolder() { system_.openMusicFolder(); }
bool HostApp::getAutostart() { return system_.getAutostart(); }
bool HostApp::setAutostart(bool enable) { return system_.setAutostart(enable); }
std::wstring HostApp::pickWallpaperDialog() { return system_.pickWallpaperDialog(); }

void HostApp::httpGet(const std::wstring& url, const std::string& headers, uint32_t timeoutMs,
                      size_t maxBytes, HttpCallback cb) {
  system_.httpGet(url, headers, timeoutMs, maxBytes, std::move(cb));
}

// ==================== HostServices：媒体 ====================

bool HostApp::mediaAvailable() const { return media_.available(); }
void HostApp::mediaStart() { media_.start(); }
void HostApp::mediaStop() { media_.stop(); }
bool HostApp::mediaCommand(const std::string& cmd) { return media_.command(cmd); }

void HostApp::helperRequest(const std::string& cmd, uint32_t timeoutMs, HelperReply reply) {
  helper_.request(cmd, timeoutMs, std::move(reply));
}

} // namespace mt
