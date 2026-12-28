#pragma once
// Layer 1 — ScriptRuntime / QuickJS
// 宿主端 JavaScript 运行时：承载 QuickJS 上下文、定时器、任务泵与模块加载器。
// 本层不依赖 Host / Bridge；对外只暴露"执行 JS"与"投递任务"两类能力。
#include "../common/common.h"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

extern "C" {
#include "quickjs.h"
}

namespace mt {

class ModuleLoader;

// 任务投递：由 Host 层（拥有 HWND 消息循环）注入。
// Native 线程调用 postTask → Host 投递窗口消息 → 主线程 pumpFromMainThread 执行。
using TaskPoster = std::function<void()>;

// 定时器调度：由 Host 层注入（delayMs == 0 表示取消）。
using TimerScheduler = std::function<void(uint32_t)>;

class ScriptRuntime : public std::enable_shared_from_this<ScriptRuntime> {
 public:
  ScriptRuntime() = default;
  ~ScriptRuntime();

  ScriptRuntime(const ScriptRuntime&) = delete;
  ScriptRuntime& operator=(const ScriptRuntime&) = delete;

  // 创建 QuickJS 运行时与上下文，安装内置定时器与模块加载器。
  bool init(const std::string& appRootUtf8);
  // 释放上下文、运行时与模块缓存。
  void shutdown();

  bool ready() const { return ctx_ != nullptr; }
  JSContext* ctx() const { return ctx_; }
  JSRuntime* rt() const { return rt_; }
  const std::string& appRoot() const { return appRoot_; }

  ModuleLoader& modules() { return *modules_; }

  // ---- 任务泵 ----
  void setTaskPoster(TaskPoster poster) { taskPoster_ = std::move(poster); }
  void postTask(std::function<void()> task);
  void pumpFromMainThread();

  // ---- 定时器 ----
  void setTimerScheduler(TimerScheduler scheduler) { timerScheduler_ = std::move(scheduler); }
  void pumpTimers();
  uint32_t timerSet(uint64_t due, uint32_t intervalMs, JSValue fn);
  void clearTimer(uint32_t id);

  // ---- JS 调用 ----
  JSValue evalStr(const std::string& code, const std::string& filename);
  bool evalFile(const std::string& path);
  bool callGlobal(const char* name, int argc, JSValueConst* argv);
  // 全局函数是否存在（启动自检：脚本读到了但执行时抛异常时，入口函数会缺失）
  bool hasGlobalFunction(const char* name) const;
  void runJobs();
  void reportException(JSValue ex);       // 接管 ex 的所有权
  void reportError(JSValueConst val);     // 仅记录，不接管

  // ---- 在途原生回调持有的 JSValue ----
  // promise 的 resolve 函数被 C++ 回调捕获后会一直引用着 context 里的 promise 对象。
  // 若它在 context 释放之后才被释放（或干脆不释放），QuickJS 在 JS_FreeRuntime 末尾的
  // assert(list_empty(gc_obj_list)) 会失败 → 进程停在断言框上（表现为"退不出去"）。
  // 登记在这里：关闭时（context 仍有效）统一释放；正常完成时由回调释放并摘除。
  // 全部在 JS 线程调用，无需加锁。
  int holdPendingValue(JSValue v);        // 登记并返回句柄（0 = 无效）
  void releasePendingValue(int handle);   // 释放并摘除（context 有效时）
  void forgetPendingValue(int handle);    // 只摘除不释放（context 已释放）

  // ---- 值转换 ----
  JSValue toUint8Array(const uint8_t* data, size_t len);
  bool readBytes(JSValueConst val, std::vector<uint8_t>& out);

 private:
  struct TimerRec {
    uint64_t dueMs = 0;
    uint32_t intervalMs = 0;   // 0 => 一次性
    JSValue fn = JS_UNDEFINED;
  };

  void rescheduleTimer();

  JSRuntime* rt_ = nullptr;
  JSContext* ctx_ = nullptr;
  bool shutdownDone_ = false;       // shutdown 幂等：退出路径会调用两次
  ModuleLoader* modules_ = nullptr;
  std::string appRoot_;

  std::mutex mu_;
  std::deque<std::function<void()>> tasks_;

  std::mutex timerMu_;
  std::map<uint32_t, TimerRec> timers_;
  uint32_t nextTimerId_ = 1;

  TaskPoster taskPoster_;
  TimerScheduler timerScheduler_;

  struct PendingValue {
    int handle = 0;
    JSValue value = JS_UNDEFINED;
  };
  std::vector<PendingValue> pendingValues_;
  int nextPendingHandle_ = 1;
};

} // namespace mt
