#pragma once
// Layer 2 — Host：原生能力契约（HostServices）。放在 common/：Host 实现、Bridge 消费，两侧都只向下依赖 common/。
//
// 这是 Host 层对外的唯一"公共 API"。Bridge 层只能通过本接口访问原生能力，
// 禁止直接触碰窗口句柄、COM 对象或各 Manager 的内部状态，
// 从而保证 Web → Native → JS 的调用链单向、可审计、可最小授权。
//
// 实现方：HostApp（委托给 WindowManager / TrayManager / SystemManager / MediaManager）。
// 消费方：Bridge 层。
//
// 依赖方向：Host 实现本接口 → Bridge 依赖本接口（依赖倒置），二者之间不存在反向包含。
#include "common.h"

#include <functional>
#include <string>
#include <vector>

namespace mt {

// ---------- 托盘菜单项 ----------
struct TrayMenuItem {
  bool separator = false;
  bool checked = false;
  std::wstring label;
};

// ---------- 文件状态 ----------
struct FileStat {
  uint64_t size = 0;
  uint64_t mtimeMs = 0;
  bool isDir = false;
  bool isFile = false;
  uint32_t attr = 0;
};

struct DirEntry {
  std::string name;
  bool isDir = false;
  bool isFile = false;
};

// ---------- 助手进程回复回调 ----------
// ok == false 表示超时/进程不可用（对应 Node 侧 resolve(null)）。
using HelperReply = std::function<void(bool ok, const std::string& result)>;

// ---------- HTTP 回调（在 Native 线程触发，实现方负责切回 JS 线程） ----------
struct HttpReply {
  int status = 0;
  double retryAfter = 0;
  std::string body;
};
using HttpCallback = std::function<void(HttpReply)>;

class HostServices {
 public:
  virtual ~HostServices() = default;

  // ================= 应用 =================
  virtual const std::string& appRootUtf8() const = 0;
  virtual void quitApp() = 0;
  // 渲染层上报的首屏阶段（skeleton / interactive / full），仅参与启动时序决策与埋点
  virtual void onBootStage(const std::string& stage) = 0;

  // ================= 窗口（WindowManager） =================
  virtual void minimizeWindow() = 0;
  virtual void restoreWindow(bool focus) = 0;
  virtual void showWindow() = 0;
  virtual void focusWindow() = 0;
  virtual void sendWindowToBottom() = 0;
  virtual void fillScreen() = 0;
  virtual bool isWindowMinimized() const = 0;
  virtual bool isWindowVisible() const = 0;
  virtual bool isWindowFocused() const = 0;
  virtual int displayWidth() const = 0;
  virtual int displayHeight() const = 0;
  virtual int workAreaHeight() const = 0;
  virtual bool activateRunningWindow(const std::string& exePath) = 0;

  // ================= 托盘（TrayManager） =================
  // 返回被选中项的索引；无选择返回 -1。
  virtual int showTrayPopup(const std::vector<TrayMenuItem>& items) = 0;

  // ================= 界面恢复 =================
  // 托盘菜单"重新启动界面"：清除放弃状态并重建 WebView 控件（恢复进行中会拒绝）。
  virtual void retryWebView() = 0;

  // ================= 系统（SystemManager） =================
  virtual std::string getEnvVar(const std::string& name) const = 0;
  virtual std::string hostname() const = 0;
  virtual std::string username() const = 0;

  virtual bool fsExists(const std::wstring& path) const = 0;
  virtual bool fsRead(const std::wstring& path, std::vector<uint8_t>& out) = 0;
  virtual bool fsReadUtf8(const std::wstring& path, std::string& out) = 0;
  virtual bool fsWrite(const std::wstring& path, const uint8_t* data, size_t len) = 0;
  virtual bool fsStat(const std::wstring& path, FileStat& out) const = 0;
  virtual std::vector<DirEntry> fsReaddir(const std::wstring& path) = 0;
  virtual bool fsMkdirp(const std::wstring& path) = 0;
  virtual bool fsRename(const std::wstring& from, const std::wstring& to) = 0;
  virtual bool fsRemove(const std::wstring& path) = 0;
  virtual bool fsCopy(const std::wstring& from, const std::wstring& to) = 0;
  virtual bool fsRealpath(const std::wstring& path, std::string& out) = 0;
  virtual bool fsReadlink(const std::wstring& path, std::string& out) = 0;

  virtual bool regGetValue(int64_t root, const std::wstring& sub, const std::wstring& value, std::string& out) = 0;
  virtual std::vector<std::string> regEnumSubKeys(int64_t root, const std::wstring& sub, int maxCount) = 0;

  virtual std::string ansiToUtf8(const std::vector<uint8_t>& bytes) = 0;
  virtual std::wstring expandEnv(const std::wstring& in) = 0;
  virtual bool folderPath(int csidl, std::wstring& out) = 0;
  virtual bool pidlToPath(const std::vector<uint8_t>& pidl, std::wstring& out) = 0;

  virtual bool iconPngFor(const std::wstring& file, int index, std::vector<uint8_t>& out) = 0;
  virtual bool shellIconLocation(const std::wstring& path, std::wstring& outPath, int& outIndex) = 0;
  virtual bool shellIconPng(const std::wstring& path, bool small, std::vector<uint8_t>& out) = 0;
  virtual bool pngEncode(int w, int h, const std::vector<uint8_t>& rgba, std::vector<uint8_t>& out) = 0;
  virtual std::string md5Hex(const std::string& in) = 0;

  virtual uint32_t appBarGetState() = 0;
  virtual void appBarSetState(uint32_t state) = 0;
  virtual void ensureTaskbarVisible() = 0;

  virtual bool shellOpen(const std::wstring& target) = 0;
  virtual void openMusicFolder() = 0;
  virtual bool getAutostart() = 0;
  virtual bool setAutostart(bool enable) = 0;
  virtual std::wstring pickWallpaperDialog() = 0;
  virtual void httpGet(const std::wstring& url, const std::string& headers, uint32_t timeoutMs,
                       size_t maxBytes, const std::wstring& proxy, HttpCallback cb) = 0;

  // ================= 媒体（MediaManager） =================
  virtual bool mediaAvailable() const = 0;
  virtual void mediaStart() = 0;
  virtual void mediaStop() = 0;
  virtual bool mediaCommand(const std::string& cmd) = 0;
  // 系统类查询（net/bt/vol/bri）与媒体通道共用同一个助手进程。
  virtual void helperRequest(const std::string& cmd, uint32_t timeoutMs, HelperReply reply) = 0;
};

} // namespace mt
