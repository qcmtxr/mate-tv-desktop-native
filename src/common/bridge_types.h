#pragma once
// Layer 3 — Bridge：跨层通信契约。放在 common/：Host 与 Bridge 共用，两侧都只向下依赖 common/。
//
// HostEventSink：Host → Bridge 的唯一事件出口。
//   Host 层不感知 QuickJS / WebView2，所有原生事件统一经此接口进入 Bridge 派发。
//
// WebChannel：Bridge 内部用于把消息投递到 Web 页面（Native → Web）。
#include "common.h"

#include <string>

namespace mt {

class HostEventSink {
 public:
  virtual ~HostEventSink() = default;

  // 事件名与负载：
  //   "window"          → "focus" | "blur" | "show" | "display-change" | "resume"
  //   "hotkey"          → 热键 ID（"1" / "2"）
  //   "tray"            → "left" | "right"
  //   "pageLoadFailed"  → WebView2 错误状态码
  //   "helperState"     → SMTC 状态 JSON
  //   "helperProgress"  → 播放进度 JSON
  virtual void onHostEvent(const char* name, const std::string& payload) = 0;

  // 宿主在关闭 WebView2 之前请求 Bridge 释放 Web 通道持有的 COM 引用，
  // 保证渲染进程可以正常退出。
  virtual void releaseWebChannel() = 0;
};

class WebChannel {
 public:
  virtual ~WebChannel() = default;
  virtual void postToWeb(const std::string& jsonUtf8) = 0;
  virtual bool isWebLoading() const = 0;
};

} // namespace mt
