#pragma once
// Layer 1 — ScriptRuntime / ModuleLoader
// 宿主端 CommonJS 模块加载器。
// 职责：请求解析 → 沙箱路径校验 → 读取源码 → 编译执行 → 缓存导出。
// 边界：只支持内置模块与相对/绝对路径模块；不实现 npm 包解析。
// 沙箱：所有解析结果必须位于应用根目录之内。
#include "../common/common.h"

#include <map>
#include <string>

extern "C" {
#include "quickjs.h"
}

namespace mt {

class ModuleLoader {
 public:
  ModuleLoader(JSContext* ctx, std::string appRootUtf8);
  ~ModuleLoader();

  ModuleLoader(const ModuleLoader&) = delete;
  ModuleLoader& operator=(const ModuleLoader&) = delete;

  // 注册内置模块（NodeCompatibility 层提供）。relativeFile 相对 <appRoot>/js/nodecompat/
  void registerBuiltin(const std::string& name, const std::string& relativeFile);

  // 安装全局 __requireHost(request, fromDir?)
  void install();

  const std::string& appRoot() const { return appRoot_; }

  // 加载模块并返回其 exports（调用方负责释放返回值）
  JSValue require(const std::string& request, const std::string& fromDir);

 private:
  bool isBuiltin(const std::string& request) const;
  bool resolveBuiltinPath(const std::string& name, std::wstring& outPath) const;
  bool resolveFilePath(const std::string& request, const std::string& fromDir, std::wstring& outPath) const;
  bool withinRoot(const std::wstring& path) const;
  JSValue loadFile(const std::wstring& path);
  JSValue makeRequireFn(const std::string& dirUtf8);

  JSContext* ctx_ = nullptr;
  std::string appRoot_;
  std::wstring appRootW_;
  std::map<std::string, std::string> builtins_;   // name → nodecompat 相对文件名
  std::map<std::string, JSValue> cache_;          // 解析 ID → exports
  JSValue requireFactory_ = JS_UNDEFINED;
};

} // namespace mt
