#pragma once
// Bridge：统一管理 WebView、QuickJS 与 Native 三者之间的通信。
//
// 内部两条通道：
//   JS → Native      （JsNativeBridge）  宿主原生能力 → QuickJS 白名单绑定
//   WebView → Native （WebViewBridge）   页面消息/资源/权限 → 宿主
//
// Bridge 是唯一允许同时接触 WebView2、QuickJS 与原生能力的地方；
// Host 层只通过 HostEventSink 与 HostServices 两个契约与其交互，不直接调用任何一层。
#include "../common/common.h"
#include "../script_runtime/js_engine.h"
#include "../common/host_services.h"
#include "../common/bridge_types.h"
#include "js_native_bridge.h"
#include "webview_bridge.h"

#include "WebView2.h"

namespace mt {

class Bridge : public HostEventSink {
 public:
  Bridge(ScriptRuntime& runtime, HostServices& host);
  ~Bridge() override;

  Bridge(const Bridge&) = delete;
  Bridge& operator=(const Bridge&) = delete;

  // 安装 __native 到运行时
  void install();
  // 注册 / 释放 WebView 通道
  void attachWebView(ICoreWebView2* webview, ICoreWebView2Environment* env);
  void detachWebView();

  // HostEventSink
  void onHostEvent(const char* name, const std::string& payload) override;
  void releaseWebChannel() override;

  WebViewBridge& web() { return web_; }
  JsNativeBridge& js() { return js_; }

 private:
  ScriptRuntime& runtime_;
  HostServices& host_;
  JsNativeBridge js_;
  WebViewBridge web_;
};

} // namespace mt
