#include "js_engine.h"
#include "module_loader.h"

#include <fstream>
#include <sstream>

namespace mt {

namespace {

// 定时器回调需要访问当前运行时实例；运行时在整个进程生命周期内唯一。
ScriptRuntime* g_runtime = nullptr;

JSValue js_timerMagic(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
  if (!g_runtime || argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_NewInt32(ctx, 0);
  uint32_t delay = 0;
  if (magic == 2) delay = 0;
  else if (argc > 1) {
    double d = 0; JS_ToFloat64(ctx, &d, argv[1]);
    if (d < 0 || !(d >= 0)) d = 0;
    if (d > 3600000) d = 3600000;
    delay = (uint32_t)d;
  }
  if (magic == 0 && delay < 1) delay = 1;
  uint32_t interval = (magic == 1) ? (delay ? delay : 1) : 0;
  return JS_NewUint32(ctx, g_runtime->timerSet(nowMs() + delay, interval, argv[0]));
}

JSValue js_clearTimer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  if (!g_runtime || argc < 1) return JS_UNDEFINED;
  uint32_t id = 0; JS_ToUint32(ctx, &id, argv[0]);
  g_runtime->clearTimer(id);
  return JS_UNDEFINED;
}

} // namespace

ScriptRuntime::~ScriptRuntime() { shutdown(); }

bool ScriptRuntime::init(const std::string& appRootUtf8) {
  appRoot_ = appRootUtf8;
  rt_ = JS_NewRuntime();
  if (!rt_) { logLine("[runtime] JS_NewRuntime failed"); return false; }
  // QuickJS 的栈上限是相对原生栈的绝对值：必须小于线程栈保留量（默认 2MB），
  // 否则深递归会在检查触发前撞穿原生栈直接崩溃（实测 8MB 上限 + 2MB 原生栈异常终止）。
  // 1MB = QuickJS 默认值，超限时抛 InternalError: stack overflow，由 reportException 记日志。
  JS_SetMaxStackSize(rt_, 1 * 1024 * 1024);
  JS_SetCanBlock(rt_, 0);
  ctx_ = JS_NewContext(rt_);
  if (!ctx_) { logLine("[runtime] JS_NewContext failed"); JS_FreeRuntime(rt_); rt_ = nullptr; return false; }

  g_runtime = this;

  JSValue global = JS_GetGlobalObject(ctx_);
  JS_SetPropertyStr(ctx_, global, "__nativeSetTimeout",
      JS_NewCFunctionMagic(ctx_, js_timerMagic, "__nativeSetTimeout", 2, JS_CFUNC_generic_magic, 0));
  JS_SetPropertyStr(ctx_, global, "__nativeSetInterval",
      JS_NewCFunctionMagic(ctx_, js_timerMagic, "__nativeSetInterval", 2, JS_CFUNC_generic_magic, 1));
  JS_SetPropertyStr(ctx_, global, "__nativeSetImmediate",
      JS_NewCFunctionMagic(ctx_, js_timerMagic, "__nativeSetImmediate", 2, JS_CFUNC_generic_magic, 2));
  JS_SetPropertyStr(ctx_, global, "__nativeClearTimer", JS_NewCFunction(ctx_, js_clearTimer, "__nativeClearTimer", 1));
  JS_FreeValue(ctx_, global);

  modules_ = new ModuleLoader(ctx_, appRootUtf8);
  modules_->install();
  return true;
}

void ScriptRuntime::shutdown() {
  // WinMain 退出路径会调用两次：显式幂等，避免重复释放（与 HostApp::shutdown 一致）
  if (shutdownDone_) return;
  shutdownDone_ = true;
  logLine("[quit] runtime shutdown: begin");
  if (ctx_) {
    {
      std::lock_guard<std::mutex> lk(timerMu_);
      for (auto& kv : timers_) JS_FreeValue(ctx_, kv.second.fn);
      timers_.clear();
    }
    if (timerScheduler_) timerScheduler_(0);
    // 关闭前释放"在途原生回调持有的 JSValue"（promise 的 resolve 函数）：
    // 它们引用着 context 里的对象，若活过 context 释放，QuickJS 在 JS_FreeRuntime 末尾的
    // assert(list_empty(gc_obj_list)) 会失败 → 断言框弹出、进程退不出去（GUI 程序看起来像挂死）。
    // 实测触发条件：退出时仍有在途 HTTP 请求（渲染层的天气/定位请求）。
    if (!pendingValues_.empty()) {
      logLine("[quit] runtime shutdown: releasing pending values n=" + std::to_string(pendingValues_.size()));
      for (auto& pv : pendingValues_) JS_FreeValue(ctx_, pv.value);
      pendingValues_.clear();
    }
    delete modules_;
    modules_ = nullptr;
    logLine("[quit] runtime shutdown: freeing context");
    JS_FreeContext(ctx_);
    ctx_ = nullptr;
    logLine("[quit] runtime shutdown: context freed");
  }
  if (rt_) {
    logLine("[quit] runtime shutdown: freeing runtime");
    JS_FreeRuntime(rt_);
    rt_ = nullptr;
    logLine("[quit] runtime shutdown: runtime freed");
  }
  logLine("[quit] runtime shutdown: done");
  g_runtime = nullptr;
}

uint32_t ScriptRuntime::timerSet(uint64_t due, uint32_t intervalMs, JSValue fn) {
  uint32_t id;
  {
    std::lock_guard<std::mutex> lk(timerMu_);
    id = nextTimerId_++;
    timers_.emplace(id, TimerRec{due, intervalMs, JS_DupValue(ctx_, fn)});
  }
  rescheduleTimer();
  return id;
}

void ScriptRuntime::clearTimer(uint32_t id) {
  if (!ctx_) return;
  {
    std::lock_guard<std::mutex> lk(timerMu_);
    auto it = timers_.find(id);
    if (it != timers_.end()) {
      JS_FreeValue(ctx_, it->second.fn);
      timers_.erase(it);
    }
  }
  rescheduleTimer();
}

void ScriptRuntime::rescheduleTimer() {
  if (!timerScheduler_) return;
  uint64_t now = nowMs();
  uint64_t nextDue = 0;
  bool any = false;
  {
    std::lock_guard<std::mutex> lk(timerMu_);
    for (const auto& kv : timers_) {
      if (!any || kv.second.dueMs < nextDue) { nextDue = kv.second.dueMs; any = true; }
    }
  }
  if (!any) { timerScheduler_(0); return; }
  uint64_t delta = nextDue > now ? (nextDue - now) : 1;
  timerScheduler_((uint32_t)(delta < 1 ? 1 : delta));
}

void ScriptRuntime::pumpTimers() {
  if (!ctx_) return;
  uint64_t now = nowMs();
  std::vector<uint32_t> dueIds;
  {
    std::lock_guard<std::mutex> lk(timerMu_);
    for (const auto& kv : timers_) if (kv.second.dueMs <= now) dueIds.push_back(kv.first);
  }
  for (uint32_t id : dueIds) {
    JSValue fn = JS_UNDEFINED;
    {
      std::lock_guard<std::mutex> lk(timerMu_);
      auto it = timers_.find(id);
      if (it == timers_.end()) continue;
      fn = JS_DupValue(ctx_, it->second.fn);
      if (it->second.intervalMs > 0) {
        it->second.dueMs = nowMs() + it->second.intervalMs;
      } else {
        JS_FreeValue(ctx_, it->second.fn);
        timers_.erase(it);
      }
    }
    JSValue r = JS_Call(ctx_, fn, JS_UNDEFINED, 0, nullptr);
    JS_FreeValue(ctx_, fn);
    // JS_EXCEPTION 只是标记，真实异常对象必须用 JS_GetException 取出，否则日志永远是 "?"
    if (JS_IsException(r)) reportException(JS_GetException(ctx_));
    else JS_FreeValue(ctx_, r);
    runJobs();
  }
  rescheduleTimer();
}

void ScriptRuntime::postTask(std::function<void()> task) {
  {
    std::lock_guard<std::mutex> lk(mu_);
    tasks_.push_back(std::move(task));
  }
  if (taskPoster_) taskPoster_();
}

void ScriptRuntime::pumpFromMainThread() {
  for (;;) {
    std::function<void()> task;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (tasks_.empty()) break;
      task = std::move(tasks_.front());
      tasks_.pop_front();
    }
    if (task && ctx_) task();
    if (ctx_) runJobs();
  }
}

JSValue ScriptRuntime::evalStr(const std::string& code, const std::string& filename) {
  if (!ctx_) return JS_UNDEFINED;
  JSValue r = JS_Eval(ctx_, code.c_str(), code.size(), filename.c_str(), JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(r)) {
    JSValue ex = JS_GetException(ctx_);
    reportException(ex);
  } else {
    JS_FreeValue(ctx_, r);
  }
  runJobs();
  return JS_UNDEFINED;
}

bool ScriptRuntime::evalFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { logLine("[runtime] cannot open file: " + path); return false; }
  std::ostringstream ss; ss << f.rdbuf();
  evalStr(ss.str(), path);
  return true;
}

bool ScriptRuntime::callGlobal(const char* name, int argc, JSValueConst* argv) {
  if (!ctx_) return false;
  JSValue global = JS_GetGlobalObject(ctx_);
  JSValue fn = JS_GetPropertyStr(ctx_, global, name);
  JS_FreeValue(ctx_, global);
  if (!JS_IsFunction(ctx_, fn)) { JS_FreeValue(ctx_, fn); return false; }
  JSValue r = JS_Call(ctx_, fn, JS_UNDEFINED, argc, argv);
  JS_FreeValue(ctx_, fn);
  // 同 pumpTimers：先取真实异常对象再上报
  if (JS_IsException(r)) reportException(JS_GetException(ctx_));
  else JS_FreeValue(ctx_, r);
  runJobs();
  return true;
}

int ScriptRuntime::holdPendingValue(JSValue v) {
  if (JS_IsUndefined(v) || JS_IsNull(v)) return 0;
  int h = nextPendingHandle_++;
  pendingValues_.push_back(PendingValue{h, v});
  return h;
}

void ScriptRuntime::releasePendingValue(int handle) {
  if (!handle) return;
  for (size_t i = 0; i < pendingValues_.size(); i++) {
    if (pendingValues_[i].handle != handle) continue;
    JSValue v = pendingValues_[i].value;
    pendingValues_.erase(pendingValues_.begin() + (long)i);
    if (ctx_) JS_FreeValue(ctx_, v);
    return;
  }
}

void ScriptRuntime::forgetPendingValue(int handle) {
  if (!handle) return;
  for (size_t i = 0; i < pendingValues_.size(); i++) {
    if (pendingValues_[i].handle == handle) {
      pendingValues_.erase(pendingValues_.begin() + (long)i);
      return;
    }
  }
}

bool ScriptRuntime::hasGlobalFunction(const char* name) const {
  if (!ctx_ || !name) return false;
  JSValue g = JS_GetGlobalObject(ctx_);
  JSValue v = JS_GetPropertyStr(ctx_, g, name);
  bool ok = JS_IsFunction(ctx_, v);
  JS_FreeValue(ctx_, v);
  JS_FreeValue(ctx_, g);
  return ok;
}

void ScriptRuntime::runJobs() {
  if (!ctx_) return;
  for (int i = 0; i < 2000; i++) {
    JSContext* pctx = nullptr;
    int r = JS_ExecutePendingJob(rt_, &pctx);
    if (r <= 0) {
      if (r < 0 && ctx_) {
        JSValue ex = JS_GetException(ctx_);
        reportException(ex);
      }
      return;
    }
  }
}

void ScriptRuntime::reportException(JSValue ex) {
  if (!ctx_) {
    // ctx 已释放：JS_FreeValue 内部要取 ctx->rt，ctx 为空会直接空指针解引用。
    // 运行时还在就用 JS_FreeValueRT 释放；连运行时都没了只能丢弃（宁可泄漏也不能崩）。
    if (rt_) JS_FreeValueRT(rt_, ex);
    return;
  }
  if (JS_IsUndefined(ex) || JS_IsNull(ex)) {
    // 没有异常对象：JS_GetPropertyStr 会在非对象上再抛一个 TypeError，把上下文搞脏
    logLine("[js] exception: (no exception object)");
    JS_FreeValue(ctx_, ex);
    return;
  }
  JSValue msgV = JS_GetPropertyStr(ctx_, ex, "message");
  JSValue stk = JS_GetPropertyStr(ctx_, ex, "stack");
  const char* m = JS_ToCString(ctx_, msgV);
  const char* st = JS_ToCString(ctx_, stk);
  const char* s = JS_ToCString(ctx_, ex);
  std::string line = std::string("[js] exception: ") + (m ? m : "?") + " | stack: " + (st ? st : "?") + " | val: " + (s ? s : "?");
  logLine(line);
  if (m) JS_FreeCString(ctx_, m);
  if (st) JS_FreeCString(ctx_, st);
  if (s) JS_FreeCString(ctx_, s);
  JS_FreeValue(ctx_, msgV); JS_FreeValue(ctx_, stk); JS_FreeValue(ctx_, ex);
}

void ScriptRuntime::reportError(JSValueConst val) {
  if (!ctx_) return;
  const char* s = JS_ToCString(ctx_, val);
  logLine(std::string("[js] error return: ") + (s ? s : "?"));
  if (s) JS_FreeCString(ctx_, s);
}

JSValue ScriptRuntime::toUint8Array(const uint8_t* data, size_t len) {
  if (!ctx_) return JS_UNDEFINED;
  JSValue ab = JS_NewArrayBufferCopy(ctx_, data, len);
  // QuickJS 2026 js_typed_array_constructor() reads argv[1] (offset) and
  // argv[2] (length) unconditionally when argv[0] is an ArrayBuffer.
  JSValue argv[3] = {ab, JS_NewInt32(ctx_, 0), JS_NewInt32(ctx_, (int32_t)len)};
  JSValue ta = JS_NewTypedArray(ctx_, 3, argv, JS_TYPED_ARRAY_UINT8);
  JS_FreeValue(ctx_, argv[1]);
  JS_FreeValue(ctx_, argv[2]);
  JS_FreeValue(ctx_, ab);
  return ta;
}

bool ScriptRuntime::readBytes(JSValueConst val, std::vector<uint8_t>& out) {
  if (!ctx_) { out.clear(); return false; }
  size_t offset = 0, byteLen = 0, elemSize = 1;
  JSValue ab = JS_GetTypedArrayBuffer(ctx_, val, &offset, &byteLen, &elemSize);
  if (!JS_IsException(ab) && JS_IsObject(ab)) {
    size_t total = 0;
    uint8_t* base = JS_GetArrayBuffer(ctx_, &total, ab);
    JS_FreeValue(ctx_, ab);
    if (!base) { out.clear(); return true; }
    if (offset > total) return false;
    size_t n = std::min(byteLen, total - offset);
    out.assign(base + offset, base + offset + n);
    return true;
  }
  JS_FreeValue(ctx_, ab);
  JSValue ex = JS_GetException(ctx_);
  JS_FreeValue(ctx_, ex);
  size_t sz = 0;
  uint8_t* p = JS_GetArrayBuffer(ctx_, &sz, val);
  if (!p) {
    // 非 ArrayBuffer/TypedArray 入参：JS_GetArrayBuffer 会抛 TypeError，
    // 必须就地消耗，否则异常残留在上下文里，污染后续无关的 JS 调用。
    JS_FreeValue(ctx_, JS_GetException(ctx_));
    out.clear();
    return false;
  }
  out.clear();
  if (sz > 0) out.assign(p, p + sz);
  return true;
}

} // namespace mt
