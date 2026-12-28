#include "js_native_bridge.h"

#include <algorithm>
#include <memory>

namespace mt {

namespace {

JsNativeBridge* bridgeFrom(JSContext* c, JSValue* func_data) {
  if (!func_data) return nullptr;
  int64_t ptr = 0;
  JS_ToInt64(c, &ptr, func_data[0]);
  return (JsNativeBridge*)(uintptr_t)ptr;
}

std::string argStr(JSContext* c, int argc, JSValueConst* argv, int i) {
  if (i >= argc) return "";
  const char* s = JS_ToCString(c, argv[i]);
  std::string r = s ? s : "";
  if (s) JS_FreeCString(c, s);
  return r;
}

std::wstring argStrW(JSContext* c, int argc, JSValueConst* argv, int i) {
  if (i >= argc) return L"";
  const char* s = JS_ToCString(c, argv[i]);
  std::wstring r = s ? utf8ToWide(s) : L"";
  if (s) JS_FreeCString(c, s);
  return r;
}

const uint8_t kEmptyBytes[1] = {0};

// ---------- 文件系统 ----------
JSValue jsFsRead(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::wstring p = argStrW(c, argc, argv, 0);
  std::vector<uint8_t> b;
  bool ok = self->host().fsRead(p, b);
  // 与旧实现保持一致：区分"文件不存在"（null）与"空文件"（空数组）
  if (!ok && !self->host().fsExists(p)) return JS_NULL;
  if (b.empty()) return self->runtime().toUint8Array(kEmptyBytes, 0);
  return self->runtime().toUint8Array(b.data(), b.size());
}

JSValue jsFsReadUtf8(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::wstring p = argStrW(c, argc, argv, 0);
  std::string out;
  if (!self->host().fsReadUtf8(p, out)) return JS_NULL;
  return JS_NewStringLen(c, out.c_str(), out.size());
}

JSValue jsFsWrite(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::wstring p = argStrW(c, argc, argv, 0);
  std::vector<uint8_t> bytes;
  if (argc > 1 && JS_IsString(argv[1])) {
    std::string u = argStr(c, argc, argv, 1);
    bytes.assign(u.begin(), u.end());
  } else if (argc > 1) {
    self->runtime().readBytes(argv[1], bytes);
  }
  return JS_NewBool(c, self->host().fsWrite(p, bytes.data(), bytes.size()));
}

JSValue jsFsExists(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  return JS_NewBool(c, self->host().fsExists(argStrW(c, argc, argv, 0)));
}

JSValue jsFsStat(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  FileStat st;
  if (!self->host().fsStat(argStrW(c, argc, argv, 0), st)) return JS_NULL;
  JSValue obj = JS_NewObject(c);
  JS_SetPropertyStr(c, obj, "size", JS_NewInt64(c, (int64_t)st.size));
  JS_SetPropertyStr(c, obj, "mtimeMs", JS_NewFloat64(c, (double)st.mtimeMs));
  JS_SetPropertyStr(c, obj, "isDir", JS_NewBool(c, st.isDir));
  JS_SetPropertyStr(c, obj, "isFile", JS_NewBool(c, st.isFile));
  JS_SetPropertyStr(c, obj, "attr", JS_NewUint32(c, st.attr));
  return obj;
}

JSValue jsFsReaddir(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  bool withTypes = argc > 1 && JS_ToBool(c, argv[1]);
  auto entries = self->host().fsReaddir(argStrW(c, argc, argv, 0));
  JSValue arr = JS_NewArray(c);
  uint32_t idx = 0;
  for (const auto& e : entries) {
    if (withTypes) {
      JSValue o = JS_NewObject(c);
      JS_SetPropertyStr(c, o, "name", JS_NewStringLen(c, e.name.c_str(), e.name.size()));
      JS_SetPropertyStr(c, o, "isDir", JS_NewBool(c, e.isDir));
      JS_SetPropertyStr(c, o, "isFile", JS_NewBool(c, e.isFile));
      JS_SetPropertyUint32(c, arr, idx++, o);
    } else {
      JS_SetPropertyUint32(c, arr, idx++, JS_NewStringLen(c, e.name.c_str(), e.name.size()));
    }
  }
  return arr;
}

JSValue jsFsMkdirp(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  return JS_NewBool(c, self->host().fsMkdirp(argStrW(c, argc, argv, 0)));
}

JSValue jsFsRename(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  return JS_NewBool(c, self->host().fsRename(argStrW(c, argc, argv, 0), argStrW(c, argc, argv, 1)));
}

JSValue jsFsRm(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  return JS_NewBool(c, self->host().fsRemove(argStrW(c, argc, argv, 0)));
}

JSValue jsFsCopy(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  return JS_NewBool(c, self->host().fsCopy(argStrW(c, argc, argv, 0), argStrW(c, argc, argv, 1)));
}

JSValue jsFsRealpath(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::string out;
  if (!self->host().fsRealpath(argStrW(c, argc, argv, 0), out)) return JS_NULL;
  return JS_NewStringLen(c, out.c_str(), out.size());
}

JSValue jsFsReadlink(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::string out;
  if (!self->host().fsReadlink(argStrW(c, argc, argv, 0), out)) return JS_NULL;
  return JS_NewStringLen(c, out.c_str(), out.size());
}

// ---------- 环境与设备 ----------
JSValue jsGetEnv(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::string v = self->host().getEnvVar(argStr(c, argc, argv, 0));
  if (v.empty()) return JS_UNDEFINED;
  return JS_NewStringLen(c, v.c_str(), v.size());
}

JSValue jsHostname(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::string u = self->host().hostname();
  return JS_NewStringLen(c, u.c_str(), u.size());
}

JSValue jsUsername(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::string u = self->host().username();
  return JS_NewStringLen(c, u.c_str(), u.size());
}

// ---------- 注册表 ----------
JSValue jsRegGetValue(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  int64_t root = 0;
  JS_ToInt64(c, &root, argv[0]);
  std::string out;
  if (!self->host().regGetValue(root, argStrW(c, argc, argv, 1), argStrW(c, argc, argv, 2), out)) return JS_NULL;
  return JS_NewStringLen(c, out.c_str(), out.size());
}

JSValue jsRegEnumSubKeys(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  int64_t root = 0;
  JS_ToInt64(c, &root, argv[0]);
  int maxCount = 600;
  if (argc > 2) JS_ToInt32(c, &maxCount, argv[2]);
  auto keys = self->host().regEnumSubKeys(root, argStrW(c, argc, argv, 1), maxCount);
  JSValue arr = JS_NewArray(c);
  uint32_t idx = 0;
  for (const auto& k : keys) JS_SetPropertyUint32(c, arr, idx++, JS_NewStringLen(c, k.c_str(), k.size()));
  return arr;
}

// ---------- Shell 辅助 ----------
JSValue jsAnsiToUtf8(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::vector<uint8_t> b;
  if (argc > 0) self->runtime().readBytes(argv[0], b);
  std::string u = self->host().ansiToUtf8(b);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

JSValue jsExpandEnv(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::wstring w = self->host().expandEnv(argStrW(c, argc, argv, 0));
  std::string u = wideToUtf8(w);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

JSValue jsFolderPath(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  int csidl = 0;
  JS_ToInt32(c, &csidl, argv[0]);
  std::wstring w;
  if (!self->host().folderPath(csidl, w)) return JS_NULL;
  std::string u = wideToUtf8(w);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

JSValue jsPidlToPath(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::vector<uint8_t> b;
  if (argc > 0) self->runtime().readBytes(argv[0], b);
  std::wstring w;
  if (!self->host().pidlToPath(b, w)) return JS_NULL;
  std::string u = wideToUtf8(w);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

// ---------- 图标与图像 ----------
JSValue jsIconPngFor(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  int index = 0;
  if (argc > 1 && !JS_IsUndefined(argv[1])) JS_ToInt32(c, &index, argv[1]);
  std::vector<uint8_t> png;
  if (!self->host().iconPngFor(argStrW(c, argc, argv, 0), index, png)) return JS_NULL;
  if (png.empty()) return JS_NULL;
  return self->runtime().toUint8Array(png.data(), png.size());
}

JSValue jsShellIconLocation(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::wstring path;
  int index = 0;
  if (!self->host().shellIconLocation(argStrW(c, argc, argv, 0), path, index)) return JS_NULL;
  std::string u = wideToUtf8(path);
  JSValue o = JS_NewObject(c);
  JS_SetPropertyStr(c, o, "path", JS_NewStringLen(c, u.c_str(), u.size()));
  JS_SetPropertyStr(c, o, "index", JS_NewInt32(c, index));
  return o;
}

JSValue jsShellIconPng(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  bool small = argc > 1 && JS_ToBool(c, argv[1]);
  std::vector<uint8_t> png;
  if (!self->host().shellIconPng(argStrW(c, argc, argv, 0), small, png)) return JS_NULL;
  if (png.empty()) return JS_NULL;
  return self->runtime().toUint8Array(png.data(), png.size());
}

JSValue jsPngEncode(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  int32_t w = 0, h = 0;
  JS_ToInt32(c, &w, argv[0]);
  JS_ToInt32(c, &h, argv[1]);
  std::vector<uint8_t> rgba;
  if (argc > 2) self->runtime().readBytes(argv[2], rgba);
  std::vector<uint8_t> png;
  if (!self->host().pngEncode(w, h, rgba, png)) return JS_NULL;
  if (png.empty()) return JS_NULL;
  return self->runtime().toUint8Array(png.data(), png.size());
}

JSValue jsMd5Hex(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::string s = self->host().md5Hex(argStr(c, argc, argv, 0));
  return JS_NewStringLen(c, s.c_str(), s.size());
}

// ---------- 窗口 ----------
JSValue jsSendToBottom(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().sendWindowToBottom();
  return JS_UNDEFINED;
}

JSValue jsFillScreen(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().fillScreen();
  return JS_UNDEFINED;
}

JSValue jsAppBarGetState(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  return JS_NewUint32(c, bridgeFrom(c, fd)->host().appBarGetState());
}

JSValue jsAppBarSetState(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  uint32_t st = 0;
  JS_ToUint32(c, &st, argv[0]);
  bridgeFrom(c, fd)->host().appBarSetState(st);
  return JS_UNDEFINED;
}

JSValue jsEnsureTaskbarVisible(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().ensureTaskbarVisible();
  return JS_UNDEFINED;
}

JSValue jsDisplayInfo(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  int w = self->host().displayWidth();
  int h = self->host().displayHeight();
  int workH = self->host().workAreaHeight();
  JSValue o = JS_NewObject(c);
  JS_SetPropertyStr(c, o, "taskbar", JS_NewInt32(c, std::max(0, h - workH)));
  JS_SetPropertyStr(c, o, "width", JS_NewInt32(c, w));
  JS_SetPropertyStr(c, o, "height", JS_NewInt32(c, h));
  return o;
}

JSValue jsMinimizeWindow(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().minimizeWindow();
  return JS_UNDEFINED;
}

JSValue jsRestoreWindow(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().restoreWindow(true);
  return JS_UNDEFINED;
}

JSValue jsRestoreWindowNoFocus(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().restoreWindow(false);
  return JS_UNDEFINED;
}

JSValue jsShowWindow(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().showWindow();
  return JS_UNDEFINED;
}

// 渲染层上报首屏阶段（skeleton / interactive / full），宿主据此决定首次显示时机并打点
JSValue jsBootStage(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().onBootStage(argStr(c, argc, argv, 0));
  return JS_UNDEFINED;
}

JSValue jsFocusWindow(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().focusWindow();
  return JS_UNDEFINED;
}

JSValue jsIsMinimized(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  return JS_NewBool(c, bridgeFrom(c, fd)->host().isWindowMinimized());
}

JSValue jsIsVisible(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  return JS_NewBool(c, bridgeFrom(c, fd)->host().isWindowVisible());
}

JSValue jsIsFocused(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  return JS_NewBool(c, bridgeFrom(c, fd)->host().isWindowFocused());
}

JSValue jsIsLoading(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  return JS_NewBool(c, bridgeFrom(c, fd)->web().isWebLoading());
}

JSValue jsActivateRunningWindow(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  return JS_NewBool(c, self->host().activateRunningWindow(argStr(c, argc, argv, 0)));
}

// ---------- Shell 动作 ----------
JSValue jsShellOpen(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  return JS_NewBool(c, self->host().shellOpen(argStrW(c, argc, argv, 0)));
}

JSValue jsOpenMusicFolder(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().openMusicFolder();
  return JS_UNDEFINED;
}

JSValue jsGetAutostart(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  return JS_NewBool(c, bridgeFrom(c, fd)->host().getAutostart());
}

JSValue jsSetAutostart(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  bool on = argc > 0 && JS_ToBool(c, argv[0]);
  return JS_NewBool(c, bridgeFrom(c, fd)->host().setAutostart(on));
}

JSValue jsPickWallpaperDialog(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  std::wstring w = bridgeFrom(c, fd)->host().pickWallpaperDialog();
  std::string u = wideToUtf8(w);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

// ---------- 网络 ----------
JSValue jsHttpGet(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::wstring url = argStrW(c, argc, argv, 0);
  std::string headers = argStr(c, argc, argv, 1);
  uint32_t timeoutMs = 8000, maxBytes = 512 * 1024;
  if (argc > 2) JS_ToUint32(c, &timeoutMs, argv[2]);
  if (argc > 3) JS_ToUint32(c, &maxBytes, argv[3]);
  // 第 5 参：仅本次请求显式使用的本机代理（如 http://127.0.0.1:7897）；空 = 直连。不读系统代理。
  std::wstring proxy;
  if (argc > 4) proxy = argStrW(c, argc, argv, 4);

  JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
  JSValue promise = JS_NewPromiseCapability(c, resolving);
  JSValue resolveFn = resolving[0];
  JS_FreeValue(c, resolving[1]);
  // resolveFn 会被原生回调捕获，生命周期可能比 context 还长（请求还没回来就退出）。
  // 登记到运行时：关闭时统一释放，否则 JS_FreeRuntime 末尾的断言会失败 → 进程退不出去。
  const int resolveHandle = self->runtime().holdPendingValue(resolveFn);

  // weak_ptr：工作线程可能在运行时析构之后才回调（shutdownHttp 有界等待后会 detach），
  // lock() 失败即放弃，绝不解引用已析构的运行时。
  std::weak_ptr<ScriptRuntime> rtWeak = self->runtime().weak_from_this();
  self->host().httpGet(url, headers, timeoutMs, maxBytes, proxy, [rtWeak, resolveFn, resolveHandle](HttpReply r) mutable {
    // 工作线程回调 → 切回 JS 线程再 resolve
    auto rt = rtWeak.lock();
    if (!rt) return;  // 运行时已释放，放弃本次回调
    rt->postTask([rt, resolveFn, resolveHandle, r]() mutable {
      JSContext* cc = rt->ctx();
      if (!cc) { rt->forgetPendingValue(resolveHandle); return; }  // 运行时已释放，放弃本次回调
      JSValue obj = JS_NewObject(cc);
      JS_SetPropertyStr(cc, obj, "status", JS_NewInt32(cc, r.status));
      JS_SetPropertyStr(cc, obj, "retryAfter", JS_NewFloat64(cc, r.retryAfter));
      JS_SetPropertyStr(cc, obj, "body", JS_NewStringLen(cc, r.body.data(), r.body.size()));
      JSValue res = JS_Call(cc, resolveFn, JS_UNDEFINED, 1, &obj);
      // JS_EXCEPTION 仅为标记：必须用 JS_GetException 取出真实异常对象
      if (JS_IsException(res)) rt->reportException(JS_GetException(cc));
      else JS_FreeValue(cc, res);
      JS_FreeValue(cc, obj);
      // 释放 resolveFn 并从登记表摘除（登记表拥有这份引用）
      rt->releasePendingValue(resolveHandle);
    });
  });
  return promise;
}

// ---------- 媒体 / 助手通道 ----------
JSValue jsMediaAvailable(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  return JS_NewBool(c, bridgeFrom(c, fd)->host().mediaAvailable());
}

JSValue jsMediaStart(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().mediaStart();
  return JS_UNDEFINED;
}

JSValue jsMediaStop(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().mediaStop();
  return JS_UNDEFINED;
}

JSValue jsMediaCommand(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  return JS_NewBool(c, self->host().mediaCommand(argStr(c, argc, argv, 0)));
}

JSValue jsHelperRequest(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  std::string cmd = argStr(c, argc, argv, 0);
  uint32_t timeoutMs = 8000;
  if (argc > 1) JS_ToUint32(c, &timeoutMs, argv[1]);

  JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
  JSValue promise = JS_NewPromiseCapability(c, resolving);
  JSValue resolveFn = resolving[0];
  JS_FreeValue(c, resolving[1]);
  // 同 httpGet：resolveFn 登记到运行时，避免活过 context 释放
  const int resolveHandle = self->runtime().holdPendingValue(resolveFn);

  std::weak_ptr<ScriptRuntime> rtWeak = self->runtime().weak_from_this();
  self->host().helperRequest(cmd, timeoutMs, [rtWeak, resolveFn, resolveHandle](bool ok, const std::string& result) mutable {
    auto rt = rtWeak.lock();
    if (!rt) return;  // 运行时已释放，放弃本次回调
    rt->postTask([rt, resolveFn, resolveHandle, ok, result]() mutable {
      JSContext* cc = rt->ctx();
      if (!cc) { rt->forgetPendingValue(resolveHandle); return; }
      JSValue v = ok ? JS_NewStringLen(cc, result.c_str(), result.size()) : JS_NULL;
      JSValue res = JS_Call(cc, resolveFn, JS_UNDEFINED, 1, &v);
      if (JS_IsException(res)) rt->reportException(JS_GetException(cc));
      else JS_FreeValue(cc, res);
      JS_FreeValue(cc, v);
      rt->releasePendingValue(resolveHandle);
    });
  });
  return promise;
}

// ---------- 托盘 ----------
JSValue jsTrayPopup(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  if (argc < 1 || !JS_IsArray(c, argv[0])) return JS_NewInt32(c, -1);
  std::vector<TrayMenuItem> items;
  uint32_t idx = 0;
  for (;;) {
    JSValue item = JS_GetPropertyUint32(c, argv[0], idx);
    if (JS_IsUndefined(item)) { JS_FreeValue(c, item); break; }
    TrayMenuItem mi;
    JSValue sepV = JS_GetPropertyStr(c, item, "sep");
    JSValue labelV = JS_GetPropertyStr(c, item, "label");
    JSValue chkV = JS_GetPropertyStr(c, item, "checked");
    mi.separator = JS_ToBool(c, sepV);
    mi.checked = JS_ToBool(c, chkV);
    const char* ls = JS_IsUndefined(labelV) ? nullptr : JS_ToCString(c, labelV);
    if (ls) mi.label = utf8ToWide(ls);
    if (ls) JS_FreeCString(c, ls);
    JS_FreeValue(c, sepV);
    JS_FreeValue(c, labelV);
    JS_FreeValue(c, chkV);
    JS_FreeValue(c, item);
    items.push_back(std::move(mi));
    idx++;
  }
  return JS_NewInt32(c, self->host().showTrayPopup(items));
}

// 界面恢复：托盘菜单"重新启动界面"（宿主侧入口，不经过渲染层）
JSValue jsRetryWebView(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  self->host().retryWebView();
  return JS_UNDEFINED;
}

// ---------- 应用 ----------
JSValue jsPostToWeb(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  auto* self = bridgeFrom(c, fd);
  self->web().postToWeb(argStr(c, argc, argv, 0));
  return JS_UNDEFINED;
}

JSValue jsQuitNow(JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* fd) {
  bridgeFrom(c, fd)->host().quitApp();
  return JS_UNDEFINED;
}

JSValue jsLog(JSContext* c, JSValueConst, int argc, JSValueConst* argv, int, JSValue* fd) {
  logLine(std::string("[js:") + argStr(c, argc, argv, 0) + "] " + argStr(c, argc, argv, 1));
  return JS_UNDEFINED;
}

} // namespace

JsNativeBridge::JsNativeBridge(ScriptRuntime& runtime, HostServices& host, WebChannel& web)
    : runtime_(runtime), host_(host), web_(web) {}

JsNativeBridge::~JsNativeBridge() {}

void JsNativeBridge::install() {
  JSContext* c = runtime_.ctx();
  if (!c) return;
  JSValue global = JS_GetGlobalObject(c);
  JSValue n = JS_NewObject(c);

  JSValue data[1] = {JS_NewInt64(c, (int64_t)(uintptr_t)this)};
  auto def = [&](const char* name, JSCFunctionData* fn, int len) {
    JSValue v = JS_NewCFunctionData(c, fn, len, 0, 1, data);
    JS_SetPropertyStr(c, n, name, v);
  };

  def("fsRead", jsFsRead, 1);
  def("fsReadUtf8", jsFsReadUtf8, 1);
  def("fsWrite", jsFsWrite, 2);
  def("fsExists", jsFsExists, 1);
  def("fsStat", jsFsStat, 1);
  def("fsReaddir", jsFsReaddir, 2);
  def("fsMkdirp", jsFsMkdirp, 1);
  def("fsRename", jsFsRename, 2);
  def("fsRm", jsFsRm, 1);
  def("fsRealpath", jsFsRealpath, 1);
  def("fsReadlink", jsFsReadlink, 1);
  def("fsCopy", jsFsCopy, 2);
  def("getEnv", jsGetEnv, 1);
  def("hostname", jsHostname, 0);
  def("username", jsUsername, 0);
  def("regGetValue", jsRegGetValue, 3);
  def("regEnumSubKeys", jsRegEnumSubKeys, 3);
  def("ansiToUtf8", jsAnsiToUtf8, 1);
  def("expandEnv", jsExpandEnv, 1);
  def("folderPath", jsFolderPath, 1);
  def("pidlToPath", jsPidlToPath, 1);
  def("iconPngFor", jsIconPngFor, 2);
  def("shellIconLocation", jsShellIconLocation, 1);
  def("shellIconPng", jsShellIconPng, 2);
  def("pngEncode", jsPngEncode, 3);
  def("md5Hex", jsMd5Hex, 1);
  def("sendToBottom", jsSendToBottom, 0);
  def("fillScreen", jsFillScreen, 0);
  def("appBarGetState", jsAppBarGetState, 0);
  def("appBarSetState", jsAppBarSetState, 1);
  def("ensureTaskbarVisible", jsEnsureTaskbarVisible, 0);
  def("displayInfo", jsDisplayInfo, 0);
  def("minimizeWindow", jsMinimizeWindow, 0);
  def("restoreWindow", jsRestoreWindow, 0);
  def("restoreWindowNoFocus", jsRestoreWindowNoFocus, 0);
  def("showWindow", jsShowWindow, 0);
  def("bootStage", jsBootStage, 1);
  def("focusWindow", jsFocusWindow, 0);
  def("isMinimized", jsIsMinimized, 0);
  def("isVisible", jsIsVisible, 0);
  def("isFocused", jsIsFocused, 0);
  def("isLoading", jsIsLoading, 0);
  def("activateRunningWindow", jsActivateRunningWindow, 1);
  def("shellOpen", jsShellOpen, 1);
  def("openMusicFolder", jsOpenMusicFolder, 0);
  def("getAutostart", jsGetAutostart, 0);
  def("setAutostart", jsSetAutostart, 1);
  def("pickWallpaperDialog", jsPickWallpaperDialog, 0);
  def("httpGet", jsHttpGet, 5);
  def("mediaAvailable", jsMediaAvailable, 0);
  def("mediaStart", jsMediaStart, 0);
  def("mediaStop", jsMediaStop, 0);
  def("mediaCommand", jsMediaCommand, 1);
  def("helperRequest", jsHelperRequest, 2);
  def("trayPopup", jsTrayPopup, 1);
  def("retryWebView", jsRetryWebView, 0);
  def("postToWeb", jsPostToWeb, 1);
  def("quitNow", jsQuitNow, 0);
  def("log", jsLog, 2);

  JS_FreeValue(c, data[0]);
  JS_SetPropertyStr(c, global, "__native", n);
  JS_FreeValue(c, global);
}

void JsNativeBridge::onHostEvent(const char* name, const std::string& payload) {
  // QuickJS 非线程安全：来自工作线程的宿主事件统一编组回 JS 线程执行。
  // （助手进程的 reader/watchdog 线程会经 MediaManager → HostSink 到达这里。）
  if (std::this_thread::get_id() != jsThread_) {
    std::string n = name ? name : "";
    runtime_.postTask([this, n, payload] { dispatchHostEvent(n, payload); });
    return;
  }
  dispatchHostEvent(name ? name : "", payload);
}

void JsNativeBridge::dispatchHostEvent(const std::string& n, const std::string& payload) {
  JSContext* c = runtime_.ctx();
  if (!c) return;
  if (n == "window") {
    JSValue a = JS_NewStringLen(c, payload.c_str(), payload.size());
    runtime_.callGlobal("__onWindowEvent", 1, &a);
    JS_FreeValue(c, a);
  } else if (n == "hotkey") {
    JSValue a = JS_NewStringLen(c, payload.c_str(), payload.size());
    runtime_.callGlobal("__onHotkey", 1, &a);
    JS_FreeValue(c, a);
  } else if (n == "tray") {
    JSValue a = JS_NewStringLen(c, payload.c_str(), payload.size());
    runtime_.callGlobal("__onTrayClick", 1, &a);
    JS_FreeValue(c, a);
  } else if (n == "pageLoadFailed") {
    runtime_.callGlobal("__onPageLoadFailed", 0, nullptr);
  } else if (n == "helperState") {
    JSValue a = JS_NewStringLen(c, payload.c_str(), payload.size());
    runtime_.callGlobal("__onHelperState", 1, &a);
    JS_FreeValue(c, a);
  } else if (n == "helperProgress") {
    JSValue a = JS_NewStringLen(c, payload.c_str(), payload.size());
    runtime_.callGlobal("__onHelperProgress", 1, &a);
    JS_FreeValue(c, a);
  }
}

} // namespace mt
