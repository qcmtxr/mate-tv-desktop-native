#pragma once
// Host / WindowManager：宿主窗口的唯一所有者。
// 职责：窗口创建与销毁、显示状态机（显示/最小化/恢复/聚焦）、
//       桌面置底与铺满屏幕、显示器尺寸查询、热键注册、目标窗口激活。
// 生命周期：create() 成功后 hwnd() 有效；destroy() 释放窗口句柄。
// 本类不持有任何 COM 对象，也不直接触碰 WebView2。
#include "../common/common.h"

#include <string>

namespace mt {

class WindowManager {
 public:
  WindowManager() = default;
  ~WindowManager();

  WindowManager(const WindowManager&) = delete;
  WindowManager& operator=(const WindowManager&) = delete;

  // 创建宿主窗口（置底、无边框、覆盖主显示器）
  bool create(HINSTANCE inst, WNDPROC wndProc, const std::wstring& title);
  void destroy();

  HWND hwnd() const { return hwnd_; }

  // ---- 窗口状态 ----
  void minimize();
  void restore(bool focus);
  void show();
  void focus();
  void sendToBottom();
  void fillScreen();

  bool isMinimized() const;
  bool isVisible() const;
  bool isFocused() const;

  // ---- 显示器 ----
  int displayWidth() const;
  int displayHeight() const;
  int workAreaHeight() const;

  // 查找并激活已运行的目标 exe 窗口
  bool activateRunningWindow(const std::string& exePath);

  // ---- 热键 ----
  bool registerHotkeys();
  void unregisterHotkeys();

 private:
  HWND hwnd_ = nullptr;
  HINSTANCE inst_ = nullptr;
};

} // namespace mt
