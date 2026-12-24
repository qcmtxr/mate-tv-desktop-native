#include "module_loader.h"
#include "../common/fs_util.h"

#include <algorithm>

namespace mt {

namespace {

// ---- 路径小工具（模块解析专用，不与 Host 层共享状态） ----

std::wstring joinW(const std::wstring& a, const std::wstring& b) {
  if (a.empty()) return b;
  if (b.empty()) return a;
  std::wstring r = a;
  if (r.back() != L'\\' && r.back() != L'/') r.push_back(L'\\');
  size_t i = 0;
  while (i < b.size() && (b[i] == L'\\' || b[i] == L'/')) i++;
  r.append(b, i, std::wstring::npos);
  return r;
}

std::wstring dirNameW(const std::wstring& p) {
  size_t i = p.find_last_of(L"\\/");
  if (i == std::wstring::npos) return L".";
  if (i == 0) return p.substr(0, 1);
  return p.substr(0, i);
}

std::wstring fullPathW(const std::wstring& p) {
  wchar_t buf[4096];
  DWORD n = GetFullPathNameW(p.c_str(), 4096, buf, nullptr);
  if (n == 0 || n >= 4096) return p;
  return std::wstring(buf, n);
}

std::wstring lowerW(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

bool isAbsoluteRequest(const std::string& r) {
  if (r.size() >= 2 && r[1] == ':') return true;                 // C:...
  if (r.size() >= 2 && r[0] == '\\' && r[1] == (char)92) return true; // UNC
  if (!r.empty() && r[0] == '/') return true;
  return false;
}

JSValue jsRequireHost(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValue* func_data) {
  int64_t ptr = 0;
  JS_ToInt64(ctx, &ptr, func_data[0]);
  ModuleLoader* loader = (ModuleLoader*)(uintptr_t)ptr;
  if (!loader) return JS_ThrowInternalError(ctx, "module loader unavailable");

  std::string request;
  if (argc >= 1) {
    const char* s = JS_ToCString(ctx, argv[0]);
    if (s) { request = s; JS_FreeCString(ctx, s); }
  }
  std::string fromDir;
  if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
    const char* s = JS_ToCString(ctx, argv[1]);
    if (s) { fromDir = s; JS_FreeCString(ctx, s); }
  }
  if (fromDir.empty()) fromDir = loader->appRoot() + "/js";
  return loader->require(request, fromDir);
}

} // namespace

ModuleLoader::ModuleLoader(JSContext* ctx, std::string appRootUtf8)
    : ctx_(ctx), appRoot_(std::move(appRootUtf8)) {
  appRootW_ = utf8ToWide(appRoot_);
}

ModuleLoader::~ModuleLoader() {
  if (ctx_) {
    for (auto& kv : cache_) JS_FreeValue(ctx_, kv.second);
    cache_.clear();
    JS_FreeValue(ctx_, requireFactory_);
    requireFactory_ = JS_UNDEFINED;
  }
}

void ModuleLoader::registerBuiltin(const std::string& name, const std::string& relativeFile) {
  builtins_[name] = relativeFile;
}

void ModuleLoader::install() {
  // require 闭包工厂：每次以模块所在目录调用，产出绑定该目录的 require 函数。
  const char* factorySrc =
      "(function(dir){ return function(request){ return __requireHost(request, dir); }; })";
  requireFactory_ = JS_Eval(ctx_, factorySrc, strlen(factorySrc), "<module-loader>", JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(requireFactory_)) {
    JSValue ex = JS_GetException(ctx_);
    JS_FreeValue(ctx_, ex);
    requireFactory_ = JS_UNDEFINED;
    logLine("[modules] require factory failed");
    return;
  }

  JSValue data[1] = {JS_NewInt64(ctx_, (int64_t)(uintptr_t)this)};
  JSValue fn = JS_NewCFunctionData(ctx_, jsRequireHost, 2, 0, 1, data);
  JS_FreeValue(ctx_, data[0]);
  JSValue global = JS_GetGlobalObject(ctx_);
  JS_SetPropertyStr(ctx_, global, "__requireHost", fn);
  JS_FreeValue(ctx_, global);
}

bool ModuleLoader::isBuiltin(const std::string& request) const {
  return builtins_.find(request) != builtins_.end();
}

bool ModuleLoader::resolveBuiltinPath(const std::string& name, std::wstring& outPath) const {
  auto it = builtins_.find(name);
  if (it == builtins_.end()) return false;
  outPath = joinW(joinW(appRootW_, L"js\\nodecompat"), utf8ToWide(it->second));
  return true;
}

bool ModuleLoader::withinRoot(const std::wstring& path) const {
  std::wstring root = lowerW(fullPathW(appRootW_));
  std::wstring target = lowerW(fullPathW(path));
  if (!root.empty() && root.back() != L'\\') root.push_back(L'\\');
  return target.compare(0, root.size(), root) == 0;
}

bool ModuleLoader::resolveFilePath(const std::string& request, const std::string& fromDir, std::wstring& outPath) const {
  if (request.empty()) return false;
  std::wstring full;
  if (isAbsoluteRequest(request)) {
    full = utf8ToWide(request);
  } else if (request[0] == '.') {
    full = joinW(utf8ToWide(fromDir), utf8ToWide(request));
  } else {
    // 裸模块名：未注册为内置模块时不予解析（不实现 node_modules 查找）
    return false;
  }

  // 归一化（消除 ".." / "." 片段），保证沙箱判定与缓存键一致
  full = fullPathW(full);

  std::wstring candidates[3];
  candidates[0] = full;
  candidates[1] = full + L".js";
  candidates[2] = joinW(full, L"index.js");
  for (const auto& cand : candidates) {
    if (!fileExists(cand) || isDirectory(cand)) continue;
    if (!withinRoot(cand)) continue;
    outPath = cand;
    return true;
  }
  return false;
}

JSValue ModuleLoader::makeRequireFn(const std::string& dirUtf8) {
  if (!JS_IsObject(requireFactory_)) return JS_UNDEFINED;
  JSValue arg = JS_NewString(ctx_, dirUtf8.c_str());
  JSValue fn = JS_Call(ctx_, requireFactory_, JS_UNDEFINED, 1, &arg);
  JS_FreeValue(ctx_, arg);
  return fn;
}

JSValue ModuleLoader::loadFile(const std::wstring& path) {
  std::string code;
  if (!readTextFile(path, code)) {
    JS_ThrowInternalError(ctx_, "cannot read module file: %s", wideToUtf8(path).c_str());
    return JS_EXCEPTION;
  }
  std::string filename = wideToUtf8(path);
  std::string dir = wideToUtf8(dirNameW(path));

  std::string wrapped = "(function(require,module,exports,__filename,__dirname){\n" + code +
                        "\n//# sourceURL=" + filename + "\n})";
  JSValue fn = JS_Eval(ctx_, wrapped.c_str(), wrapped.size(), filename.c_str(), JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(fn)) {
    JSValue ex = JS_GetException(ctx_);
    return JS_Throw(ctx_, ex);
  }

  JSValue mod = JS_NewObject(ctx_);
  JS_SetPropertyStr(ctx_, mod, "exports", JS_NewObject(ctx_));
  JSValue req = makeRequireFn(dir);
  JSValue exports = JS_GetPropertyStr(ctx_, mod, "exports");
  JSValue filenameV = JS_NewString(ctx_, filename.c_str());
  JSValue dirV = JS_NewString(ctx_, dir.c_str());
  JSValue argv[5] = {req, mod, exports, filenameV, dirV};
  JSValue r = JS_Call(ctx_, fn, JS_UNDEFINED, 5, argv);
  JS_FreeValue(ctx_, req);
  JS_FreeValue(ctx_, filenameV);
  JS_FreeValue(ctx_, dirV);
  JS_FreeValue(ctx_, fn);
  if (JS_IsException(r)) {
    JSValue ex = JS_GetException(ctx_);
    return JS_Throw(ctx_, ex);
  }
  JS_FreeValue(ctx_, r);
  JS_FreeValue(ctx_, exports);

  JSValue result = JS_GetPropertyStr(ctx_, mod, "exports");
  JS_FreeValue(ctx_, mod);
  return result;
}

JSValue ModuleLoader::require(const std::string& request, const std::string& fromDir) {
  if (!ctx_) return JS_UNDEFINED;

  std::string id;
  std::wstring path;
  bool builtin = isBuiltin(request);

  if (builtin) {
    id = "builtin:" + request;
    if (!resolveBuiltinPath(request, path)) {
      JS_ThrowInternalError(ctx_, "builtin module not found: %s", request.c_str());
      return JS_UNDEFINED;
    }
  } else {
    if (!resolveFilePath(request, fromDir, path)) {
      JS_ThrowInternalError(ctx_, "module not found: %s", request.c_str());
      return JS_UNDEFINED;
    }
    id = wideToUtf8(fullPathW(path));
  }

  auto cached = cache_.find(id);
  if (cached != cache_.end()) return JS_DupValue(ctx_, cached->second);

  JSValue exports = loadFile(path);
  if (JS_IsException(exports)) {
    JSValue ex = JS_GetException(ctx_);
    logLine("[modules] load failed: " + id);
    return JS_Throw(ctx_, ex);
  }
  if (!JS_IsObject(exports)) {
    logLine("[modules] exports not an object: " + id);
  }
  cache_[id] = JS_DupValue(ctx_, exports);
  return exports;
}

} // namespace mt
