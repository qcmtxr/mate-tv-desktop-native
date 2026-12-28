#pragma once
// Host / WebViewHost：WebView2 渲染层的唯一所有者。
// 职责：加载 WebView2Loader、创建环境/控制器/WebView、设置渲染参数、
//       注入 Web 层桥接脚本、维持窗口与 WebView 的边界同步、关闭与资源释放。
//
// 生命周期：create() 成功后 WebView 就绪；close() 必须先于 Bridge 的 detach() 调用，
//           以保证渲染进程可以正常退出。
//
// 故障恢复：浏览器主进程退出后，旧环境与控件都不可再用，必须重建（见 recovery_policy.h）。
//           重建通过 PostMessage(WM_MT_WEBVIEW_REBUILD) 回到消息循环执行，不在 COM 事件
//           回调栈里销毁当前对象；每次重建 generation_ 自增，旧代次的迟到回调一律丢弃。
#include "../common/common.h"
#include "../common/com_ptr.h"

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "WebView2.h"
#include "recovery_policy.h"

namespace mt {

class WebViewBridge;

class WebViewHost {
 public:
  WebViewHost() = default;
  ~WebViewHost();

  WebViewHost(const WebViewHost&) = delete;
  WebViewHost& operator=(const WebViewHost&) = delete;

  // 创建 WebView2 环境与控制器；bridge 用于注册 WebView→Native 通道
  bool create(HWND hwnd, const std::wstring& appRootW, WebViewBridge* bridge);
  // 关闭控制器并释放全部 COM 引用
  void close();

  // 同步 WebView 边界到宿主窗口
  void updateBounds();

  bool ready() const { return !!webview_; }
  HWND hwnd() const { return hwnd_; }

  // 视觉验证钩子（仅在 MATE_VERIFY_SHOT 环境变量存在时启用）
  void setQuitHandler(std::function<void()> handler) { quitHandler_ = std::move(handler); }
  // 首次显示入口（填充屏幕 + 沉底 + 显示）；何时触发由 requestShow 决定
  void setFirstShowHandler(std::function<void()> handler) { firstShowHandler_ = std::move(handler); }
  // 恢复达到重试上限、不再自动重建时通知宿主（用于让用户明确知道需要重启）
  void setRecoveryGaveUpHandler(std::function<void()> handler) { recoveryGaveUpHandler_ = std::move(handler); }
  // 失败提示的可见性可能变化（放弃恢复 / 用户重试成功）：宿主据此重绘窗口
  void setRecoveryUiHandler(std::function<void()> handler) { recoveryUiHandler_ = std::move(handler); }
  // 用户主动恢复（托盘菜单"重新启动界面"）。source 只用于日志区分来源。
  // 清除放弃状态并启动新一轮重建；恢复进行中会拒绝，避免重复点击并发重建。
  void userRetry(const char* source);
  // 是否应显示原生失败提示：已达重试上限或桥接脚本读不出来，且 WebView 已被销毁（窗口只剩宿主自己）
  bool failureScreenVisible() const { return (policy_.gaveUp || bridgeUnavailable_) && !webview_; }
  // 由宿主脚本（main_host.js 的裸初始化）调用的窗口收发口，用于启动与状态重放
  void onNavigationCompleted(bool success, int webErrorStatus);
  // 渲染层上报的首屏阶段（skeleton / interactive / full）
  void onBootStage(const std::string& stage);
  bool handleVerifyTimer(UINT_PTR timerId);

  // ---------- 以下为 WebView2 事件入口（内部使用，由 handler 转发） ----------
  void onEnvironmentReady(HRESULT hr, ICoreWebView2Environment* env, uint64_t gen);
  void onControllerReady(HRESULT hr, ICoreWebView2Controller* created, uint64_t gen);
  void onProcessFailedEvent(int kind, int reason, long exitCode, const std::string& desc, uint64_t gen);
  void onBrowserProcessExitedEvent(int exitKind, uint64_t gen);
  void onNavCompletedEvent(bool ok, int status, uint64_t gen);
  // 导航真正被 WebView2 受理的时刻：用于把 navigate → nav_done 之间的等待拆开
  void onNavStartingEvent(uint64_t gen);
  // 在消息循环里执行真正的重建（由 WM_MT_WEBVIEW_REBUILD 触发）
  void performRebuild();
  // 恢复状态（供冒烟/测试读取与日志）
  bool recoveryGaveUp() const { return policy_.gaveUp; }

 private:
  bool loadLoader();
  bool startEnvironment();
  void attachHandlersAndNavigate(uint64_t gen);
  void teardownWebView();
  void scheduleRebuild(const char* reason);
  void logRecovery(const std::string& line);
  // 失败提示可见性变化后通知宿主重绘
  void notifyRecoveryUi();

  void runVerifyCapture();
  // 抓取 WebView 内容到指定路径（不受窗口遮挡影响，用于首屏取证）
  void captureTo(const std::wstring& path);
  // MATE_VERIFY_SHOTS="path@0;path@450"：相对导航完成的多时间点抓图，最多 4 个
  void scheduleVerifyShots();
  // 首次显示：多处触发（骨架信号 / 导航完成 / 超时兜底），只有第一次生效
  void requestShow(const char* reason);
  // 启动阶段埋点：同名只记首次，直接写日志便于与渲染层时间点对齐
  void markBoot(const std::string& name);
  std::wstring verifyShotPath_;
  std::vector<std::pair<std::wstring, uint32_t>> verifySlots_;

  HWND hwnd_ = nullptr;
  std::wstring appRootW_;
  WebViewBridge* bridge_ = nullptr;
  HMODULE loaderDll_ = nullptr;
  using CreateEnvWithOptionsFn = HRESULT (STDMETHODCALLTYPE*)(PCWSTR, PCWSTR,
                                                              ICoreWebView2EnvironmentOptions*,
                                                              ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
  CreateEnvWithOptionsFn createEnvFn_ = nullptr;
  Ptr<ICoreWebView2Environment> env_;
  Ptr<ICoreWebView2Controller> controller_;
  Ptr<ICoreWebView2> webview_;
  Ptr<ICoreWebView2_3> webview3_;
  std::function<void()> quitHandler_;
  std::function<void()> firstShowHandler_;
  std::function<void()> recoveryGaveUpHandler_;
  std::function<void()> recoveryUiHandler_;
  bool verifyScheduled_ = false;
  bool shownOnce_ = false;
  bool fallbackArmed_ = false;
  bool closed_ = false;
  bool bridgeUnavailable_ = false;  // bridge.js 读不出来：界面不可用，等用户从托盘手动重试
  bool gaveUpNotified_ = false;  // 重试上限提示只发一次
  bool failUiPosted_ = false;    // 已排队一次"销毁死控件并露失败提示"，避免重复投递
  std::mutex bootMu_;
  std::map<std::string, uint64_t> bootMarks_;

  // 故障恢复
  recovery::State policy_;
  uint64_t generation_ = 0;      // 当前 WebView 代次；旧代次回调全部丢弃
  int processReloads_ = 0;       // 渲染重载计数（旧字段保留，避免日志口径中断）
};

} // namespace mt