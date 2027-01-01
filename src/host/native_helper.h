#pragma once
// Host / NativeHelper：matetv-helper.exe 子进程的宿主与行协议客户端。
// 职责：进程生命周期（启动/退出/崩溃重启）、请求-响应复用、SMTC 状态/进度事件分发。
// 由 MediaManager（媒体通道）与 SystemManager（系统查询通道）共享同一个实例。
// 生命周期：stop() 后不再重启；析构时自动停止并 join 工作线程。
#include "../common/common.h"
#include "../common/host_services.h"

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace mt {

class NativeHelper {
 public:
  using JsonHandler = std::function<void(const std::string& json)>;

  NativeHelper() = default;
  ~NativeHelper();

  NativeHelper(const NativeHelper&) = delete;
  NativeHelper& operator=(const NativeHelper&) = delete;

  void setAppRoot(const std::wstring& appRootW) { appRootW_ = appRootW; }
  bool available() const;          // 助手可执行文件是否存在
  bool start();                    // 确保进程运行
  void stop();                     // 停止并禁止重启

  // 媒体控制命令（toggle/play/pause/next/prev）
  bool command(const std::string& cmd);
  // 请求-响应（net/bt/vol/bri），超时或进程不可用时回调 ok=false
  void request(const std::string& cmd, uint32_t timeoutMs, HelperReply reply);

  void setStateHandler(JsonHandler h) { stateHandler_ = std::move(h); }
  void setProgressHandler(JsonHandler h) { progressHandler_ = std::move(h); }
  void setUnsupportedHandler(JsonHandler h) { unsupportedHandler_ = std::move(h); }

 private:
  struct Pending {
    HelperReply reply;
    uint64_t dueMs = 0;
  };

  bool spawn();
  bool startLocked();  // 已持有 lifecycleMu_ 时的启动实现（watchdog 重启用）
  void readerLoop();
  void watchdogLoop();
  void handleLine(const std::string& line);
  void onProcessExit();
  void failPending();

  std::wstring appRootW_;
  HANDLE hProcess_ = nullptr;
  HANDLE hStdin_ = nullptr;
  HANDLE hStdout_ = nullptr;

  std::thread reader_;
  std::thread watchdog_;
  std::atomic<bool> stopped_{false};
  std::atomic<bool> running_{false};

  std::mutex lifecycleMu_;   // 串行化 start/stop
  std::mutex mu_;
  std::map<int, Pending> pending_;
  int nextId_ = 1;
  int failStreak_ = 0;
  bool sawValidLine_ = false;
  // 首个输出行只是"能启动"，不等于健康：要活过 kHealthyAfterMs 或完成一次
  // 实际请求才算健康并清零失败计数，否则"输出一行立刻崩"会无限重启。
  uint64_t healthyAtMs_ = 0;  // 0 表示已判定健康或尚未收到首行
  uint64_t restartAtMs_ = 0;

  JsonHandler stateHandler_;
  JsonHandler progressHandler_;
  JsonHandler unsupportedHandler_;
};

} // namespace mt
