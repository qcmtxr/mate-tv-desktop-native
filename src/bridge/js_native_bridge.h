#pragma once
// Bridge / JS→Native：QuickJS 与宿主原生能力之间的唯一绑定层。
//
// 职责：把宿主原生能力以白名单方式暴露为全局 __native 对象；
//       所有参数都在此层校验（类型、数量、范围），并只允许访问 HostServices 契约内的能力。
//
// 最小权限：__native 只存在于宿主端 QuickJS 上下文，Web 页面无法直接触达；
//          页面只能通过 Bridge 的 WebView→Native 通道使用 window.desktop 白名单方法。
#include "../common/common.h"
#include "../script_runtime/js_engine.h"
#include "../common/host_services.h"
#include "../common/bridge_types.h"

#include <string>
#include <thread>

namespace mt {

class JsNativeBridge {
 public:
  JsNativeBridge(ScriptRuntime& runtime, HostServices& host, WebChannel& web);
  ~JsNativeBridge();

  JsNativeBridge(const JsNativeBridge&) = delete;
  JsNativeBridge& operator=(const JsNativeBridge&) = delete;

  // 安装全局 __native
  void install();

  ScriptRuntime& runtime() { return runtime_; }
  HostServices& host() { return host_; }
  WebChannel& web() { return web_; }

  // Native → JS：把宿主事件转成运行时全局回调。
  // 可能从工作线程被调用（助手 reader/watchdog 等）：自动编组回 JS 线程。
  void onHostEvent(const char* name, const std::string& payload);

 private:
  void dispatchHostEvent(const std::string& n, const std::string& payload);

  ScriptRuntime& runtime_;
  HostServices& host_;
  WebChannel& web_;
  // JS 上下文归属线程：构造发生在组合根（主线程），用于跨线程事件编组。
  std::thread::id jsThread_ = std::this_thread::get_id();
};

} // namespace mt
