#pragma once
// Host / WebViewHost：WebView2 渲染层的唯一所有者。
// 职责：加载 WebView2Loader、创建环境/控制器/WebView、设置渲染参数、
//       注入 Web 层桥接脚本、维持窗口与 WebView 的边界同步、关闭与资源释放。
//
// 生命周期：create() 成功后 WebView 就绪；close() 必须先于 Bridge 的 detach() 调用，
//           以保证渲染进程可以正常退出。
#include "../common/common.h"
#include "../common/com_ptr.h"

#include <functional>
#include <string>

#include "WebView2.h"

namespace mt {

class WebViewBridge;

class WebViewHost {
 public:
  WebViewHost() = default;
  ~WebViewHost();

  WebViewHost(const WebViewHost&) = delete;
  WebViewHost& operator=(const WebViewHost&) = delete;

  // 创建 WebView2 环境与控制器；bridge 用于注册 WebView→Native 通道
  bool create(HWND hwnd, const std::wstring& appRootW, WebViewBridge* bridge);
  // 关闭控制器并释放全部 COM 引用
  void close();

  // 同步 WebView 边界到宿主窗口
  void updateBounds();

  bool ready() const { return !!webview_; }
  HWND hwnd() const { return hwnd_; }

  // 视觉验证钩子（仅在 MATE_VERIFY_SHOT 环境变量存在时启用）
  void setQuitHandler(std::function<void()> handler) { quitHandler_ = std::move(handler); }
  // 首次导航成功后的回调（对齐原版 ready-to-show：此刻才显示窗口）
  void setFirstShowHandler(std::function<void()> handler) { firstShowHandler_ = std::move(handler); }
  void onNavigationCompleted(bool success, int webErrorStatus);
  bool handleVerifyTimer(UINT_PTR timerId);

 private:
  void runVerifyCapture();
  std::wstring verifyShotPath_;

  HWND hwnd_ = nullptr;
  std::wstring appRootW_;
  WebViewBridge* bridge_ = nullptr;
  HMODULE loaderDll_ = nullptr;
  Ptr<ICoreWebView2Environment> env_;
  Ptr<ICoreWebView2Controller> controller_;
  Ptr<ICoreWebView2> webview_;
  Ptr<ICoreWebView2_3> webview3_;
  std::function<void()> quitHandler_;
  std::function<void()> firstShowHandler_;
  bool verifyScheduled_ = false;
  bool shownOnce_ = false;
  int processReloads_ = 0;
};

} // namespace mt
