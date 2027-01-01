#pragma once
// Bridge / WebView→Native：WebView2 页面与宿主之间的唯一通信通道。
//
// 职责：
//   1. 来源校验：只接受 https://matetv.local/ 主框架发来的消息；
//   2. 消息转发：页面消息 → ScriptRuntime 的 __onWebMessage；
//   3. 资源应答：matetv-wallpaper:// 与 matetv-icon:// 自定义协议由宿主策略裁决后应答；
//   4. 权限最小化：拒绝全部 Web 权限（代码未使用剪贴板读取 API）；
//   5. 导航状态：页面就绪前缓存 Native → Web 消息，就绪后补发。
//
// 最小权限：页面无法直接触达任何系统能力，只能通过 window.desktop 的白名单通道。
#include "../common/common.h"
#include "../common/com_ptr.h"
#include "../script_runtime/js_engine.h"
#include "../common/bridge_types.h"

#include <string>
#include <vector>

#include "WebView2.h"

namespace mt {

class WebViewBridge : public WebChannel {
 public:
  explicit WebViewBridge(ScriptRuntime& runtime);
  ~WebViewBridge();

  WebViewBridge(const WebViewBridge&) = delete;
  WebViewBridge& operator=(const WebViewBridge&) = delete;

  // 注册 WebView2 事件处理器（由 Host/WebViewHost 在 WebView 创建后调用）
  void attach(ICoreWebView2* webview, ICoreWebView2Environment* env);
  void detach();

  // WebChannel：Native → Web
  void postToWeb(const std::string& jsonUtf8) override;
  bool isWebLoading() const override { return loading_; }

  // 由 Host/WebViewHost 转发导航结果
  void onNavigationCompleted(bool success, int webErrorStatus);

  // 内部事件入口（供本文件内的 WebView2 事件处理器调用）
  void onWebMessage(const std::string& jsonUtf8);
  void onResourceRequested(ICoreWebView2WebResourceRequestedEventArgs* args);

 private:
  void flushPending();

  ScriptRuntime& runtime_;
  Ptr<ICoreWebView2> webview_;
  Ptr<ICoreWebView2Environment> env_;
  bool loading_ = true;
  std::vector<std::string> pending_;
};

} // namespace mt
