#pragma once
#include "common.h"
#include <map>
extern "C" {
#include "quickjs.h"
}

namespace mt {

constexpr int WM_APP_JS_PUMP = WM_APP + 0x20;

class JsEngine {
 public:
  JSRuntime* rt = nullptr;
  JSContext* ctx = nullptr;
  HWND hwnd = nullptr;
  bool quit = false;

  struct TimerRec {
    uint64_t dueMs = 0;
    uint32_t intervalMs = 0; // 0 => one-shot
    JSValue fn = JS_UNDEFINED;
  };

  void init(HWND h);
  void shutdown();
  void postTask(std::function<void()> task);
  void pumpFromMainThread();
  void pumpTimers();

  JSValue evalFile(const std::string& path);
  JSValue evalStr(const std::string& code, const std::string& filename);
  bool callGlobal(const char* name, int argc, JSValueConst* argv);
  void runJobs();
  void reportError(JSValueConst val); // non-consuming inspect for return values

  JSValue toUint8Array(const uint8_t* data, size_t len);
  bool readBytes(JSValueConst val, std::vector<uint8_t>& out);

  // Timer APIs (also used by C timer callbacks on main thread)
  uint32_t timerSet(uint64_t due, uint32_t intervalMs, JSValue fn);
  void clearTimer(uint32_t id);
  void rescheduleTimer();
  void reportException(JSValue ex); // takes ownership of ex

  std::mutex timerMu_;
  std::map<uint32_t, TimerRec> timers_;

 private:
  std::mutex mu_;
  std::deque<std::function<void()>> tasks_;
  uint32_t nextTimerId_ = 1;
};

extern JsEngine* g_js;

} // namespace mt
