// NodeCompatibility / 宿主模块测试台：真实 QuickJS + 真实 node_compat + 真实 SystemManager。
//
// 与产品进程共用 ScriptRuntime / ModuleLoader / SystemManager（不复制实现），
// 仅把"必须有窗口/设备"的部分（窗口、托盘、WebView、助手进程、WinHTTP）换成桩：
//   fs / 注册表 / 环境变量 / shell 图标 / md5 —— 全部走产品同一份 SystemManager。
// 用法: nc_test.exe <appRoot(bin)> <cases.js>
// 环境变量: NC_HTTP_BODY_LEN（httpGet 桩返回的正文长度）、NC_LNK_*（快捷方式用例数据）
// 输出: "CASE <name> <ok|FAIL> ..."，退出码 0 表示全部通过。
#include "script_runtime/js_engine.h"
#include "script_runtime/module_loader.h"
#include "host/system_manager.h"

#include <bcrypt.h>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace mt;

namespace {

SystemManager* g_sys = nullptr;
ScriptRuntime* g_rt = nullptr;   // 产品同一份 ScriptRuntime（readBytes 等原语复用真实实现）

JSValue jsLog(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::string line;
  for (int i = 1; i < argc; i++) {
    const char* s = JS_ToCString(c, argv[i]);
    if (i > 1) line += " ";
    if (s) { line += s; JS_FreeCString(c, s); }
  }
  printf("[js] %s\n", line.c_str());
  return JS_UNDEFINED;
}

JSValue jsGetEnv(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  const char* s = argc > 0 ? JS_ToCString(c, argv[0]) : nullptr;
  std::string v = s ? g_sys->getEnvVar(s) : "";
  if (s) JS_FreeCString(c, s);
  if (v.empty()) return JS_UNDEFINED;
  return JS_NewStringLen(c, v.c_str(), v.size());
}

JSValue jsMd5(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  const char* s = argc > 0 ? JS_ToCString(c, argv[0]) : nullptr;
  std::string in = s ? s : "";
  if (s) JS_FreeCString(c, s);
  std::string out = g_sys->md5Hex(in);
  return JS_NewStringLen(c, out.c_str(), out.size());
}

// __native.httpGet 桩：与 C++ Bridge 契约一致 —— Promise<{status,retryAfter,body}>。
// 正文按 NC_HTTP_BODY_LEN 生成可复现内容，用于校验 https 分块拼接。
JSValue jsHttpGet(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  int len = 0;
  {
    std::string v = g_sys->getEnvVar("NC_HTTP_BODY_LEN");
    if (!v.empty()) len = atoi(v.c_str());
  }
  std::string body;
  body.reserve((size_t)len);
  for (int i = 0; i < len; i++) body.push_back((char)('a' + (i % 26)));
  JSValue resolving[2];
  JSValue promise = JS_NewPromiseCapability(c, resolving);
  JSValue obj = JS_NewObject(c);
  JS_SetPropertyStr(c, obj, "status", JS_NewInt32(c, 200));
  JS_SetPropertyStr(c, obj, "retryAfter", JS_NewFloat64(c, 0));
  JS_SetPropertyStr(c, obj, "body", JS_NewStringLen(c, body.data(), body.size()));
  JSValue r = JS_Call(c, resolving[0], JS_UNDEFINED, 1, &obj);
  JS_FreeValue(c, obj);
  JS_FreeValue(c, resolving[0]);
  JS_FreeValue(c, resolving[1]);
  if (JS_IsException(r)) return r;
  JS_FreeValue(c, r);
  return promise;
}

// ---- 以下是"必须有窗口/设备"的原语：桩 ----
JSValue jsNull(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NULL; }
JSValue jsFalse(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewBool(c, false); }
JSValue jsEmptyStr(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewString(c, ""); }
JSValue jsUndef(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_UNDEFINED; }
JSValue jsZero(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewInt32(c, 0); }
JSValue jsDisplayInfo(JSContext* c, JSValueConst, int, JSValueConst*) {
  JSValue o = JS_NewObject(c);
  JS_SetPropertyStr(c, o, "taskbar", JS_NewInt32(c, 40));
  JS_SetPropertyStr(c, o, "width", JS_NewInt32(c, 1920));
  JS_SetPropertyStr(c, o, "height", JS_NewInt32(c, 1080));
  return o;
}
JSValue jsHelperRequest(JSContext* c, JSValueConst, int, JSValueConst*) {
  JSValue resolving[2];
  JSValue p = JS_NewPromiseCapability(c, resolving);
  JSValue nul = JS_NULL;
  JSValue r = JS_Call(c, resolving[0], JS_UNDEFINED, 1, &nul);
  JS_FreeValue(c, resolving[0]);
  JS_FreeValue(c, resolving[1]);
  if (JS_IsException(r)) return r;
  JS_FreeValue(c, r);
  return p;
}
JSValue jsTrayPopup(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewInt32(c, -1); }

// 测试探针：上下文是否残留未消耗的异常（不属于产品 API）
JSValue jsPendingException(JSContext* c, JSValueConst, int, JSValueConst*) {
  return JS_NewBool(c, JS_HasException(c));
}

void installNative(JSContext* c) {
  JSValue g = JS_GetGlobalObject(c);
  JSValue n = JS_NewObject(c);
  auto def = [&](const char* name, JSCFunction* fn, int len) {
    JS_SetPropertyStr(c, n, name, JS_NewCFunction(c, fn, name, len));
  };
  // 真实宿主能力（SystemManager）
  def("log", jsLog, 2);
  def("getEnv", jsGetEnv, 1);
  def("md5Hex", jsMd5, 1);
  // 文件系统 / shell 图标：直接转调 SystemManager
  struct FnDef { const char* name; JSValue (*fn)(JSContext*, JSValueConst, int, JSValueConst*); int len; };
  static const FnDef defs[] = {
    {"fsRead", [](JSContext* cc, JSValueConst, int argc, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        std::vector<uint8_t> b;
        bool ok = g_sys->fsRead(p, b);
        if (!ok && !g_sys->fsExists(p)) return JS_NULL;
        static const uint8_t empty[1] = {0};
        JSValue ab = JS_NewArrayBufferCopy(cc, b.empty() ? empty : b.data(), b.size());
        JSValue argv[3] = {ab, JS_NewInt32(cc, 0), JS_NewInt32(cc, (int32_t)b.size())};
        JSValue ta = JS_NewTypedArray(cc, 3, argv, JS_TYPED_ARRAY_UINT8);
        JS_FreeValue(cc, argv[1]); JS_FreeValue(cc, argv[2]); JS_FreeValue(cc, ab);
        return ta;
      }, 1},
    {"fsReadUtf8", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        std::string out;
        if (!g_sys->fsReadUtf8(p, out)) return JS_NULL;
        return JS_NewStringLen(cc, out.c_str(), out.size());
      }, 1},
    {"fsWrite", [](JSContext* cc, JSValueConst, int argc, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        std::vector<uint8_t> bytes;
        if (argc > 1 && JS_IsString(a[1])) {
          const char* d = JS_ToCString(cc, a[1]);
          std::string u = d ? d : "";
          if (d) JS_FreeCString(cc, d);
          bytes.assign(u.begin(), u.end());
        } else if (argc > 1) {
          g_rt->readBytes(a[1], bytes);  // 与生产 jsFsWrite 同一路径
        }
        return JS_NewBool(cc, g_sys->fsWrite(p, bytes.data(), bytes.size()));
      }, 2},
    {"fsExists", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        return JS_NewBool(cc, g_sys->fsExists(p));
      }, 1},
    {"fsStat", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        FileStat st;
        if (!g_sys->fsStat(p, st)) return JS_NULL;
        JSValue o = JS_NewObject(cc);
        JS_SetPropertyStr(cc, o, "size", JS_NewInt64(cc, (int64_t)st.size));
        JS_SetPropertyStr(cc, o, "mtimeMs", JS_NewFloat64(cc, (double)st.mtimeMs));
        JS_SetPropertyStr(cc, o, "isDir", JS_NewBool(cc, st.isDir));
        JS_SetPropertyStr(cc, o, "isFile", JS_NewBool(cc, st.isFile));
        JS_SetPropertyStr(cc, o, "attr", JS_NewUint32(cc, st.attr));
        return o;
      }, 1},
    {"fsReaddir", [](JSContext* cc, JSValueConst, int argc, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        bool withTypes = argc > 1 && JS_ToBool(cc, a[1]);
        auto entries = g_sys->fsReaddir(p);
        JSValue arr = JS_NewArray(cc);
        uint32_t i = 0;
        for (const auto& e : entries) {
          if (withTypes) {
            JSValue o = JS_NewObject(cc);
            JS_SetPropertyStr(cc, o, "name", JS_NewStringLen(cc, e.name.c_str(), e.name.size()));
            JS_SetPropertyStr(cc, o, "isDir", JS_NewBool(cc, e.isDir));
            JS_SetPropertyStr(cc, o, "isFile", JS_NewBool(cc, e.isFile));
            JS_SetPropertyUint32(cc, arr, i++, o);
          } else {
            JS_SetPropertyUint32(cc, arr, i++, JS_NewStringLen(cc, e.name.c_str(), e.name.size()));
          }
        }
        return arr;
      }, 2},
    {"fsMkdirp", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        return JS_NewBool(cc, g_sys->fsMkdirp(p));
      }, 1},
    {"fsRm", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        return JS_NewBool(cc, g_sys->fsRemove(p));
      }, 1},
    {"fsRename", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s1 = JS_ToCString(cc, a[0]);
        const char* s2 = JS_ToCString(cc, a[1]);
        std::wstring p1 = s1 ? utf8ToWide(s1) : L"", p2 = s2 ? utf8ToWide(s2) : L"";
        if (s1) JS_FreeCString(cc, s1);
        if (s2) JS_FreeCString(cc, s2);
        return JS_NewBool(cc, g_sys->fsRename(p1, p2));
      }, 2},
    {"fsCopy", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s1 = JS_ToCString(cc, a[0]);
        const char* s2 = JS_ToCString(cc, a[1]);
        std::wstring p1 = s1 ? utf8ToWide(s1) : L"", p2 = s2 ? utf8ToWide(s2) : L"";
        if (s1) JS_FreeCString(cc, s1);
        if (s2) JS_FreeCString(cc, s2);
        return JS_NewBool(cc, g_sys->fsCopy(p1, p2));
      }, 2},
    {"fsRealpath", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        std::string out;
        if (!g_sys->fsRealpath(p, out)) return JS_NULL;
        return JS_NewStringLen(cc, out.c_str(), out.size());
      }, 1},
    {"fsReadlink", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        std::string out;
        if (!g_sys->fsReadlink(p, out)) return JS_NULL;
        return JS_NewStringLen(cc, out.c_str(), out.size());
      }, 1},
    {"ansiToUtf8", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        std::vector<uint8_t> b;
        g_rt->readBytes(a[0], b);  // 与生产 jsAnsiToUtf8 同一路径
        std::string u = g_sys->ansiToUtf8(b);
        return JS_NewStringLen(cc, u.c_str(), u.size());
      }, 1},
    {"regGetValue", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        int64_t root = 0;
        JS_ToInt64(cc, &root, a[0]);
        const char* s1 = JS_ToCString(cc, a[1]);
        const char* s2 = JS_ToCString(cc, a[2]);
        std::wstring sub = s1 ? utf8ToWide(s1) : L"", val = s2 ? utf8ToWide(s2) : L"";
        if (s1) JS_FreeCString(cc, s1);
        if (s2) JS_FreeCString(cc, s2);
        std::string out;
        if (!g_sys->regGetValue(root, sub, val, out)) return JS_NULL;
        return JS_NewStringLen(cc, out.c_str(), out.size());
      }, 3},
    {"regEnumSubKeys", [](JSContext* cc, JSValueConst, int argc, JSValueConst* a) -> JSValue {
        int64_t root = 0;
        JS_ToInt64(cc, &root, a[0]);
        const char* s = JS_ToCString(cc, a[1]);
        std::wstring sub = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        int32_t maxCount = 600;
        if (argc > 2) JS_ToInt32(cc, &maxCount, a[2]);
        auto keys = g_sys->regEnumSubKeys(root, sub, maxCount);
        JSValue arr = JS_NewArray(cc);
        uint32_t i = 0;
        for (const auto& k : keys) JS_SetPropertyUint32(cc, arr, i++, JS_NewStringLen(cc, k.c_str(), k.size()));
        return arr;
      }, 3},
    {"expandEnv", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        std::string u = wideToUtf8(g_sys->expandEnv(p));
        return JS_NewStringLen(cc, u.c_str(), u.size());
      }, 1},
    {"folderPath", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        int32_t csidl = 0;
        JS_ToInt32(cc, &csidl, a[0]);
        std::wstring w;
        if (!g_sys->folderPath(csidl, w)) return JS_NULL;
        std::string u = wideToUtf8(w);
        return JS_NewStringLen(cc, u.c_str(), u.size());
      }, 1},
    {"pidlToPath", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        std::vector<uint8_t> b;
        g_rt->readBytes(a[0], b);  // 与生产 jsPidlToPath 同一路径
        std::wstring w;
        if (!g_sys->pidlToPath(b, w)) return JS_NULL;
        std::string u = wideToUtf8(w);
        return JS_NewStringLen(cc, u.c_str(), u.size());
      }, 1},
    {"shellIconLocation", [](JSContext* cc, JSValueConst, int, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        std::wstring out;
        int idx = 0;
        if (!g_sys->shellIconLocation(p, out, idx)) return JS_NULL;
        JSValue o = JS_NewObject(cc);
        std::string u = wideToUtf8(out);
        JS_SetPropertyStr(cc, o, "path", JS_NewStringLen(cc, u.c_str(), u.size()));
        JS_SetPropertyStr(cc, o, "index", JS_NewInt32(cc, idx));
        return o;
      }, 1},
    {"iconPngFor", [](JSContext* cc, JSValueConst, int argc, JSValueConst* a) -> JSValue {
        const char* s = JS_ToCString(cc, a[0]);
        std::wstring p = s ? utf8ToWide(s) : L"";
        if (s) JS_FreeCString(cc, s);
        int32_t idx = 0;
        if (argc > 1 && !JS_IsUndefined(a[1])) JS_ToInt32(cc, &idx, a[1]);
        std::vector<uint8_t> png;
        if (!g_sys->iconPngFor(p, idx, png) || png.empty()) return JS_NULL;
        JSValue ab = JS_NewArrayBufferCopy(cc, png.data(), png.size());
        JSValue argv[3] = {ab, JS_NewInt32(cc, 0), JS_NewInt32(cc, (int32_t)png.size())};
        JSValue ta = JS_NewTypedArray(cc, 3, argv, JS_TYPED_ARRAY_UINT8);
        JS_FreeValue(cc, argv[1]); JS_FreeValue(cc, argv[2]); JS_FreeValue(cc, ab);
        return ta;
      }, 2},
    {"shellIconPng", jsNull, 2},
    {"pngEncode", jsNull, 3},
    {"displayInfo", jsDisplayInfo, 0},
    {"helperRequest", jsHelperRequest, 2},
    {"httpGet", jsHttpGet, 4},
    {"trayPopup", jsTrayPopup, 1},
    {"appBarGetState", jsZero, 0},
    {"isLoading", jsFalse, 0},
    {"mediaAvailable", jsFalse, 0},
    {"mediaCommand", jsFalse, 1},
    {"getAutostart", jsFalse, 0},
    {"setAutostart", jsFalse, 1},
    {"shellOpen", jsFalse, 1},
    {"activateRunningWindow", jsFalse, 1},
    {"hostname", jsEmptyStr, 0},
    {"username", jsEmptyStr, 0},
    {"pickWallpaperDialog", jsEmptyStr, 0},
    {"postToWeb", jsUndef, 1},
    {"quitNow", jsUndef, 0},
    {"mediaStart", jsUndef, 0},
    {"mediaStop", jsUndef, 0},
    {"sendToBottom", jsUndef, 0},
    {"fillScreen", jsUndef, 0},
    {"minimizeWindow", jsUndef, 0},
    {"restoreWindow", jsUndef, 0},
    {"restoreWindowNoFocus", jsUndef, 0},
    {"showWindow", jsUndef, 0},
    {"focusWindow", jsUndef, 0},
    {"openMusicFolder", jsUndef, 0},
    {"ensureTaskbarVisible", jsUndef, 0},
    {"appBarSetState", jsUndef, 1},
    {"isMinimized", jsFalse, 0},
    {"isVisible", jsFalse, 0},
    {"isFocused", jsFalse, 0},
  };
  for (const auto& d : defs) def(d.name, d.fn, d.len);
  JS_SetPropertyStr(c, g, "__native", n);
  JS_SetPropertyStr(c, g, "__ncPendingException",
                    JS_NewCFunction(c, jsPendingException, "__ncPendingException", 0));
  JS_FreeValue(c, g);
}

std::string readFileUtf8(const std::string& path, bool& ok) {
  FILE* f = fopen(path.c_str(), "rb");
  ok = f != nullptr;
  if (!f) return "";
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  std::string out(sz > 0 ? (size_t)sz : 0, '\0');
  if (sz > 0) { size_t rd = fread(out.data(), 1, (size_t)sz, f); out.resize(rd); }
  fclose(f);
  return out;
}

JSValue globalValue(JSContext* c, const char* name) {
  JSValue g = JS_GetGlobalObject(c);
  JSValue v = JS_GetPropertyStr(c, g, name);
  JS_FreeValue(c, g);
  return v;
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    printf("usage: nc_test <appRoot> <cases.js>\n");
    return 2;
  }
  const std::string appRoot = argv[1];
  const std::string casesPath = argv[2];

  SystemManager sys;
  g_sys = &sys;

  ScriptRuntime rt;
  g_rt = &rt;
  if (!rt.init(appRoot)) { printf("FATAL runtime init\n"); return 2; }
  ModuleLoader& mods = rt.modules();
  mods.registerBuiltin("fs", "fs.js");
  mods.registerBuiltin("path", "path.js");
  mods.registerBuiltin("os", "os.js");
  mods.registerBuiltin("crypto", "crypto.js");
  mods.registerBuiltin("electron", "electron.js");
  mods.registerBuiltin("https", "https.js");
  installNative(rt.ctx());

  bool ok = false;
  std::string prelude = readFileUtf8(appRoot + "\\js\\nodecompat\\prelude.js", ok);
  if (!ok) { printf("FATAL prelude missing\n"); return 2; }
  rt.evalStr("(function(){\n" + prelude + "\n}).call(globalThis);", "prelude.js");

  std::string cases = readFileUtf8(casesPath, ok);
  if (!ok) { printf("FATAL cases missing\n"); return 2; }
  rt.evalStr(cases, casesPath);

  // 驱动定时器：https.get 的分块在 setTimeout(0) 里派发
  bool finished = false;
  for (int i = 0; i < 4000; i++) {
    rt.pumpTimers();
    JSValue done = globalValue(rt.ctx(), "__testDone");
    finished = JS_ToBool(rt.ctx(), done);
    JS_FreeValue(rt.ctx(), done);
    if (finished) break;
    Sleep(1);
  }
  if (!finished) printf("CASE harness.completed FAIL 用例未跑完（脚本异常或定时器未推进）\n");

  JSValue failed = globalValue(rt.ctx(), "__testFailed");
  int32_t nfail = 0;
  JS_ToInt32(rt.ctx(), &nfail, failed);
  JS_FreeValue(rt.ctx(), failed);
  rt.shutdown();
  if (!finished) nfail += 1;
  printf("SUMMARY failures=%d\n", nfail);
  if (nfail) {
    printf("NOTE 断言失败行见上方 CASE ... FAIL\n");
  }
  return nfail == 0 ? 0 : 1;
}