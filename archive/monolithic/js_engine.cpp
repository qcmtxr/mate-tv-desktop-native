#include "js_engine.h"
#include <map>
#include <fstream>
#include <sstream>

namespace mt {

JsEngine* g_js = nullptr;
static constexpr UINT_PTR IDT_JS_TIMER = 0x7101;

void JsEngine::reportException(JSValue ex) {
  if (!ctx) { JS_FreeValue(ctx, ex); return; }
  JSValue msgV = JS_GetPropertyStr(ctx, ex, "message");
  JSValue stk = JS_GetPropertyStr(ctx, ex, "stack");
  const char* m = JS_ToCString(ctx, msgV);
  const char* st = JS_ToCString(ctx, stk);
  const char* s = JS_ToCString(ctx, ex);
  std::string line = std::string("[js] exception: ") + (m ? m : "?") + " | stack: " + (st ? st : "?") + " | val: " + (s ? s : "?");
  logLine(line);
  if (m) JS_FreeCString(ctx, m);
  if (st) JS_FreeCString(ctx, st);
  if (s) JS_FreeCString(ctx, s);
  JS_FreeValue(ctx, msgV); JS_FreeValue(ctx, stk); JS_FreeValue(ctx, ex);
}

void JsEngine::reportError(JSValueConst val) {
  const char* s = JS_ToCString(ctx, val);
  logLine(std::string("[js] error return: ") + (s ? s : "?"));
  if (s) JS_FreeCString(ctx, s);
}

void JsEngine::runJobs() {
  for (int i = 0; i < 2000; i++) {
    JSContext* pctx = nullptr;
    int r = JS_ExecutePendingJob(rt, &pctx);
    if (r <= 0) {
      if (r < 0 && ctx) {
        JSValue ex = JS_GetException(ctx);
        reportException(ex);
      }
      return;
    }
  }
}

static JSValue js_timerMagic(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
  if (!g_js || argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_NewInt32(ctx, 0);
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
  return JS_NewUint32(ctx, g_js->timerSet(nowMs() + delay, interval, argv[0]));
}

static JSValue js_clearTimer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  if (!g_js || argc < 1) return JS_UNDEFINED;
  uint32_t id = 0; JS_ToUint32(ctx, &id, argv[0]);
  g_js->clearTimer(id);
  return JS_UNDEFINED;
}

void JsEngine::init(HWND h) {
  hwnd = h;
  g_js = this;
  rt = JS_NewRuntime();
  JS_SetMaxStackSize(rt, 8 * 1024 * 1024);
  JS_SetCanBlock(rt, 0);
  ctx = JS_NewContext(rt);

  JSValue global = JS_GetGlobalObject(ctx);
  JS_SetPropertyStr(ctx, global, "__nativeSetTimeout",
      JS_NewCFunctionMagic(ctx, js_timerMagic, "__nativeSetTimeout", 2, JS_CFUNC_generic_magic, 0));
  JS_SetPropertyStr(ctx, global, "__nativeSetInterval",
      JS_NewCFunctionMagic(ctx, js_timerMagic, "__nativeSetInterval", 2, JS_CFUNC_generic_magic, 1));
  JS_SetPropertyStr(ctx, global, "__nativeSetImmediate",
      JS_NewCFunctionMagic(ctx, js_timerMagic, "__nativeSetImmediate", 2, JS_CFUNC_generic_magic, 2));
  JS_SetPropertyStr(ctx, global, "__nativeClearTimer", JS_NewCFunction(ctx, js_clearTimer, "__nativeClearTimer", 1));
  JS_FreeValue(ctx, global);
}

void JsEngine::clearTimer(uint32_t id) {
  if (!ctx) return;
  {
    std::lock_guard<std::mutex> lk(timerMu_);
    auto it = timers_.find(id);
    if (it != timers_.end()) {
      JS_FreeValue(ctx, it->second.fn);
      timers_.erase(it);
    }
  }
  rescheduleTimer();
}

void JsEngine::shutdown() {
  if (!ctx) return;
  KillTimer(hwnd, IDT_JS_TIMER);
  {
    std::lock_guard<std::mutex> lk(timerMu_);
    for (auto& kv : timers_) JS_FreeValue(ctx, kv.second.fn);
    timers_.clear();
  }
  JS_FreeContext(ctx);
  ctx = nullptr;
  JS_FreeRuntime(rt);
  rt = nullptr;
  g_js = nullptr;
}

uint32_t JsEngine::timerSet(uint64_t due, uint32_t intervalMs, JSValue fn) {
  uint32_t id;
  {
    std::lock_guard<std::mutex> lk(timerMu_);
    id = nextTimerId_++;
    timers_.emplace(id, TimerRec{due, intervalMs, JS_DupValue(ctx, fn)});
  }
  rescheduleTimer();
  return id;
}

void JsEngine::rescheduleTimer() {
  if (!hwnd) return;
  uint64_t now = nowMs();
  uint64_t nextDue = 0;
  bool any = false;
  {
    std::lock_guard<std::mutex> lk(timerMu_);
    for (const auto& kv : timers_) {
      if (!any || kv.second.dueMs < nextDue) { nextDue = kv.second.dueMs; any = true; }
    }
  }
  if (!any) { KillTimer(hwnd, IDT_JS_TIMER); return; }
  uint64_t delta = nextDue > now ? (nextDue - now) : 1;
  SetTimer(hwnd, IDT_JS_TIMER, (UINT)(delta < 1 ? 1 : delta), nullptr);
}

void JsEngine::pumpTimers() {
  if (!ctx) return;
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
      fn = JS_DupValue(ctx, it->second.fn);
      if (it->second.intervalMs > 0) {
        it->second.dueMs = nowMs() + it->second.intervalMs;
      } else {
        JS_FreeValue(ctx, it->second.fn);
        timers_.erase(it);
      }
    }
    JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 0, nullptr);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(r)) reportException(r);
    else JS_FreeValue(ctx, r);
    runJobs();
  }
  rescheduleTimer();
}

void JsEngine::postTask(std::function<void()> task) {
  {
    std::lock_guard<std::mutex> lk(mu_);
    tasks_.push_back(std::move(task));
  }
  if (hwnd) PostMessageW(hwnd, WM_APP_JS_PUMP, 0, 0);
}

void JsEngine::pumpFromMainThread() {
  for (;;) {
    std::function<void()> task;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (tasks_.empty()) break;
      task = std::move(tasks_.front());
      tasks_.pop_front();
    }
    if (task && ctx) task();
    if (ctx) runJobs();
  }
}

JSValue JsEngine::evalStr(const std::string& code, const std::string& filename) {
  JSValue r = JS_Eval(ctx, code.c_str(), code.size(), filename.c_str(), JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(r)) {
    JSValue ex = JS_GetException(ctx);
    reportException(ex);
  } else {
    JS_FreeValue(ctx, r);
  }
  runJobs();
  return JS_UNDEFINED;
}

JSValue JsEngine::evalFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { logLine("[js] cannot open file: " + path); return JS_UNDEFINED; }
  std::ostringstream ss; ss << f.rdbuf();
  return evalStr(ss.str(), path);
}

bool JsEngine::callGlobal(const char* name, int argc, JSValueConst* argv) {
  if (!ctx) return false;
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue fn = JS_GetPropertyStr(ctx, global, name);
  JS_FreeValue(ctx, global);
  if (!JS_IsFunction(ctx, fn)) { JS_FreeValue(ctx, fn); return false; }
  JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, argc, argv);
  JS_FreeValue(ctx, fn);
  if (JS_IsException(r)) reportException(r);
  else JS_FreeValue(ctx, r);
  runJobs();
  return true;
}

JSValue JsEngine::toUint8Array(const uint8_t* data, size_t len) {
  JSValue ab = JS_NewArrayBufferCopy(ctx, data, len);
  // QuickJS 2026 js_typed_array_constructor() reads argv[1] (offset) and
  // argv[2] (length) unconditionally when argv[0] is an ArrayBuffer.
  JSValue argv[3] = {ab, JS_NewInt32(ctx, 0), JS_NewInt32(ctx, (int32_t)len)};
  JSValue ta = JS_NewTypedArray(ctx, 3, argv, JS_TYPED_ARRAY_UINT8);
  JS_FreeValue(ctx, argv[1]);
  JS_FreeValue(ctx, argv[2]);
  JS_FreeValue(ctx, ab);
  return ta;
}

bool JsEngine::readBytes(JSValueConst val, std::vector<uint8_t>& out) {
  size_t offset = 0, byteLen = 0, elemSize = 1;
  JSValue ab = JS_GetTypedArrayBuffer(ctx, val, &offset, &byteLen, &elemSize);
  if (!JS_IsException(ab) && JS_IsObject(ab)) {
    size_t total = 0;
    uint8_t* base = JS_GetArrayBuffer(ctx, &total, ab);
    JS_FreeValue(ctx, ab);
    if (!base) { out.clear(); return true; }
    if (offset > total) return false;
    size_t n = std::min(byteLen, total - offset);
    out.assign(base + offset, base + offset + n);
    return true;
  }
  JS_FreeValue(ctx, ab);
  JSValue ex = JS_GetException(ctx);
  JS_FreeValue(ctx, ex);
  size_t sz = 0;
  uint8_t* p = JS_GetArrayBuffer(ctx, &sz, val);
  if (!p && sz > 0) return false;
  out.clear();
  if (p && sz > 0) out.assign(p, p + sz);
  return true;
}

} // namespace mt
