#pragma once
// Host / HostApp：宿主层门面与组合根。
//
// 职责：创建并持有 WindowManager / TrayManager / SystemManager / MediaManager /
//       NativeHelper / WebViewHost；承载窗口消息循环与消息路由；
//       以 HostServices 契约向 Bridge 暴露原生能力；把原生事件经 HostEventSink 交给 Bridge。
//
// 边界：Host 层不直接调用 QuickJS，也不直接调用 WebView2 的页面 API；
//       与运行时的交互仅限于"任务泵 / 定时器泵"两个回调。
#include "../common/common.h"
#include "../common/bridge_types.h"
#include "../common/host_services.h"
#include "media_manager.h"
#include "native_helper.h"
#include "system_manager.h"
#include "tray_manager.h"
#include "webview_host.h"
#include "window_manager.h"

#include <functional>
#include <string>

namespace mt {

class WebViewBridge;

class HostApp : public HostServices {
 public:
  HostApp() = default;
  ~HostApp() override;

  HostApp(const HostApp&) = delete;
  HostApp& operator=(const HostApp&) = delete;

  // 启动：创建窗口、托盘、热键、助手通道与 WebView2
  bool startup(HINSTANCE inst, const std::wstring& appRootW, HostEventSink* sink, WebViewBridge* webBridge);

  // 关闭：按依赖倒序释放（Bridge 通道 → WebView → 助手 → 托盘 → 窗口）
  void shutdown();

  // 消息循环（返回进程退出码）
  int runMessageLoop();

  HWND windowHandle() const { return window_.hwnd(); }

  // 运行时泵回调（由组合根注入，避免 Host 直接依赖 QuickJS）
  void setRuntimePumps(std::function<void()> pumpTasks, std::function<void()> pumpTimers) {
    pumpTasks_ = std::move(pumpTasks);
    pumpTimers_ = std::move(pumpTimers);
  }

  // ================= HostServices =================
  const std::string& appRootUtf8() const override { return appRootUtf8_; }
  void quitApp() override;
  void onBootStage(const std::string& stage) override;

  void minimizeWindow() override;
  void restoreWindow(bool focus) override;
  void showWindow() override;
  void focusWindow() override;
  void sendWindowToBottom() override;
  void fillScreen() override;
  bool isWindowMinimized() const override;
  bool isWindowVisible() const override;
  bool isWindowFocused() const override;
  int displayWidth() const override;
  int displayHeight() const override;
  int workAreaHeight() const override;
  bool activateRunningWindow(const std::string& exePath) override;

  int showTrayPopup(const std::vector<TrayMenuItem>& items) override;
  void retryWebView() override;

  std::string getEnvVar(const std::string& name) const override;
  std::string hostname() const override;
  std::string username() const override;

  bool fsExists(const std::wstring& path) const override;
  bool fsRead(const std::wstring& path, std::vector<uint8_t>& out) override;
  bool fsReadUtf8(const std::wstring& path, std::string& out) override;
  bool fsWrite(const std::wstring& path, const uint8_t* data, size_t len) override;
  bool fsStat(const std::wstring& path, FileStat& out) const override;
  std::vector<DirEntry> fsReaddir(const std::wstring& path) override;
  bool fsMkdirp(const std::wstring& path) override;
  bool fsRename(const std::wstring& from, const std::wstring& to) override;
  bool fsRemove(const std::wstring& path) override;
  bool fsCopy(const std::wstring& from, const std::wstring& to) override;
  bool fsRealpath(const std::wstring& path, std::string& out) override;
  bool fsReadlink(const std::wstring& path, std::string& out) override;

  bool regGetValue(int64_t root, const std::wstring& sub, const std::wstring& value, std::string& out) override;
  std::vector<std::string> regEnumSubKeys(int64_t root, const std::wstring& sub, int maxCount) override;

  std::string ansiToUtf8(const std::vector<uint8_t>& bytes) override;
  std::wstring expandEnv(const std::wstring& in) override;
  bool folderPath(int csidl, std::wstring& out) override;
  bool pidlToPath(const std::vector<uint8_t>& pidl, std::wstring& out) override;

  bool iconPngFor(const std::wstring& file, int index, std::vector<uint8_t>& out) override;
  bool shellIconLocation(const std::wstring& path, std::wstring& outPath, int& outIndex) override;
  bool shellIconPng(const std::wstring& path, bool small, std::vector<uint8_t>& out) override;
  bool pngEncode(int w, int h, const std::vector<uint8_t>& rgba, std::vector<uint8_t>& out) override;
  std::string md5Hex(const std::string& in) override;

  uint32_t appBarGetState() override;
  void appBarSetState(uint32_t state) override;
  void ensureTaskbarVisible() override;

  bool shellOpen(const std::wstring& target) override;
  void openMusicFolder() override;
  bool getAutostart() override;
  bool setAutostart(bool enable) override;
  std::wstring pickWallpaperDialog() override;
  void httpGet(const std::wstring& url, const std::string& headers, uint32_t timeoutMs,
               size_t maxBytes, const std::wstring& proxy, HttpCallback cb) override;

  bool mediaAvailable() const override;
  void mediaStart() override;
  void mediaStop() override;
  bool mediaCommand(const std::string& cmd) override;
  void helperRequest(const std::string& cmd, uint32_t timeoutMs, HelperReply reply) override;

 private:
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  void emit(const char* name, const std::string& payload);
  // 恢复失败的原生提示：不依赖 WebView / 渲染层 JS / IPC，直接 GDI 绘制
  void paintRecoveryFailure(HDC hdc, const RECT& rc);
  // 绘制一次非空提示后记录尺寸，作为"提示确实被画出来"的可验证证据
  void logFailureScreenIfNeeded(const RECT& rc);

  WindowManager window_;
  TrayManager tray_;
  SystemManager system_;
  NativeHelper helper_;
  MediaManager media_;
  WebViewHost webview_;

  HostEventSink* sink_ = nullptr;
  WebViewBridge* webBridge_ = nullptr;
  std::function<void()> pumpTasks_;
  std::function<void()> pumpTimers_;

  std::string appRootUtf8_;
  std::wstring appRootW_;
  bool quitting_ = false;
  bool quitMessagePosted_ = false;
  bool failScreenLogged_ = false;  // 失败提示绘制日志只记一次
  bool shutdownDone_ = false;      // shutdown 幂等：析构函数与退出路径都会调用
};

} // namespace mt
