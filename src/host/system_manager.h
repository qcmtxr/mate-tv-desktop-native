#pragma once
// Host / SystemManager：系统级原生能力的唯一所有者。
// 职责：文件系统、环境变量、注册表、Shell 集成（打开/选择文件/开机自启）、
//       图标与 PNG 编码、任务栏 AppBar 状态、HTTP(S) 访问。
// 不含窗口/托盘/媒体：那些分别由 WindowManager / TrayManager / MediaManager 负责。
#include "../common/common.h"
#include "host_services.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace mt {

class SystemManager {
 public:
  SystemManager() = default;
  ~SystemManager() { shutdownHttp(); }

  SystemManager(const SystemManager&) = delete;
  SystemManager& operator=(const SystemManager&) = delete;

  void setOwnerWindow(HWND hwnd) { owner_ = hwnd; }

  // ---- 文件系统 ----
  bool fsExists(const std::wstring& path) const;
  bool fsRead(const std::wstring& path, std::vector<uint8_t>& out);
  bool fsReadUtf8(const std::wstring& path, std::string& out);
  bool fsWrite(const std::wstring& path, const uint8_t* data, size_t len);
  bool fsStat(const std::wstring& path, FileStat& out) const;
  std::vector<DirEntry> fsReaddir(const std::wstring& path);
  bool fsMkdirp(const std::wstring& path);
  bool fsRename(const std::wstring& from, const std::wstring& to);
  bool fsRemove(const std::wstring& path);
  bool fsCopy(const std::wstring& from, const std::wstring& to);
  bool fsRealpath(const std::wstring& path, std::string& out);
  bool fsReadlink(const std::wstring& path, std::string& out);

  // ---- 环境与设备 ----
  std::string getEnvVar(const std::string& name) const;
  std::string hostname() const;
  std::string username() const;

  // ---- 注册表 ----
  bool regGetValue(int64_t root, const std::wstring& sub, const std::wstring& value, std::string& out);
  std::vector<std::string> regEnumSubKeys(int64_t root, const std::wstring& sub, int maxCount);

  // ---- Shell 辅助 ----
  std::string ansiToUtf8(const std::vector<uint8_t>& bytes);
  std::wstring expandEnv(const std::wstring& in);
  bool folderPath(int csidl, std::wstring& out);
  bool pidlToPath(const std::vector<uint8_t>& pidl, std::wstring& out);

  // ---- 图标与图像 ----
  bool iconPngFor(const std::wstring& file, int index, std::vector<uint8_t>& out);
  bool shellIconLocation(const std::wstring& path, std::wstring& outPath, int& outIndex);
  bool shellIconPng(const std::wstring& path, bool small, std::vector<uint8_t>& out);
  bool pngEncode(int w, int h, const std::vector<uint8_t>& rgba, std::vector<uint8_t>& out);

  // ---- 摘要 ----
  std::string md5Hex(const std::string& in);

  // ---- 任务栏 AppBar ----
  uint32_t appBarGetState();
  void appBarSetState(uint32_t state);
  void ensureTaskbarVisible();

  // ---- Shell 动作 ----
  bool shellOpen(const std::wstring& target);
  void openMusicFolder();
  bool getAutostart();
  bool setAutostart(bool enable);
  std::wstring pickWallpaperDialog();

  // ---- 网络 ----
  // 网络：网络层只走显式策略，不读也不依赖系统代理（WINHTTP_ACCESS_TYPE_NO_PROXY）。
  // proxy 为空 = 直连；非空形如 "http://127.0.0.1:7897" = 仅本次请求显式经该本机代理（检查更新自启加速器用）。
  // 异步：在工作线程完成网络 IO，cb 在调用线程触发（由 Bridge 负责切回 JS 线程）。
  // 工作线程登记在册：完成即回收，退出时由 shutdownHttp() 有界等待。
  void httpGet(const std::wstring& url, const std::string& headers, uint32_t timeoutMs,
               size_t maxBytes, const std::wstring& proxy, HttpCallback cb);
  // 拆除：等待在途请求（最多约 2s），超时的放弃等待（进程即将退出）
  void shutdownHttp();

 private:
  HWND owner_ = nullptr;
  std::mutex httpMu_;
  std::vector<std::pair<std::thread, std::shared_ptr<std::atomic<bool>>>> httpWorkers_;
};

} // namespace mt
