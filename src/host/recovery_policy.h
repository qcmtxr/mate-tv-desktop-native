#pragma once
// Layer 2 — Host：WebView2 进程故障的恢复策略（纯逻辑，不依赖 COM，便于单测）。
//
// 为什么不直接写在 WebViewHost 里：故障类型的判定、事件去重、重试上限和"关闭后失效"
// 是这套恢复里最容易出错的逻辑（ProcessFailed 与 BrowserProcessExited 顺序不保证、
// BrowserProcessExited 在正常关闭时也会触发），把它做成无副作用的状态机才能被自动化验证。
//
// kind 取值为 COREWEBVIEW2_PROCESS_FAILED_KIND 的数值，避免这里依赖 WebView2 头文件：
//   0 BROWSER_EXITED / 1 RENDER_EXITED / 2 RENDER_UNRESPONSIVE / 3 FRAME_RENDER_EXITED
//   4 UTILITY_EXITED / 5 SANDBOX_HELPER_EXITED / 6 GPU_EXITED / 7 PPAPI_PLUGIN_EXITED
//   8 PPAPI_BROKER_EXITED / 9 UNKNOWN_EXITED
#include <cstdint>
#include <string>
#include <vector>

namespace mt {
namespace recovery {

enum class Action {
  None,          // 只记录，不动控件
  ReloadRender,  // 对当前 WebView 重载（渲染进程退出/无响应）
  Rebuild,       // 重建环境与控件（浏览器进程退出）
};

struct State {
  bool closing = false;              // 应用正在退出：此后任何恢复动作都失效
  bool browserLost = false;          // 浏览器主进程已判定退出
  bool rebuildPending = false;       // 已排队一次重建，尚未执行
  bool gaveUp = false;               // 达到重试上限，明确失败，等待人工重启
  int rebuilds = 0;                  // 本次运行累计重建次数（日志/展示用）
  // 上限按时间窗口计：桌面常驻场景下"每次运行 2 次"会让偶发崩溃在长时间运行后更快触顶，
  // 而窗口滚动能在"抑制崩溃循环"和"长期偶发仍可恢复"之间取平衡。
  int maxRebuildsInWindow = 2;
  uint64_t windowMs = 30ull * 60ull * 1000ull;
  std::vector<uint64_t> rebuildStamps;  // 窗口内的重建时间戳（单调递增）
  int renderReloads = 0;
  int maxRenderReloads = 2;
};

// ProcessFailed 事件的决策。返回 Rebuild 时调用方必须走 recoveryBeginRebuild 去重。
inline Action onProcessFailed(State& s, int kind) {
  if (s.closing) return Action::None;
  switch (kind) {
    case 0:  // BROWSER_PROCESS_EXITED
      s.browserLost = true;
      return Action::Rebuild;
    case 1:  // RENDER_PROCESS_EXITED
    case 2:  // RENDER_PROCESS_UNRESPONSIVE
      // 浏览器主进程已经死了，再对旧控件 Navigate 只会作用在失效环境上
      if (s.browserLost) return Action::None;
      if (s.renderReloads >= s.maxRenderReloads) return Action::None;
      ++s.renderReloads;
      return Action::ReloadRender;
    default:
      // FRAME_RENDER / UTILITY / SANDBOX_HELPER / GPU / PPAPI / UNKNOWN：只记录，
      // 这些由 WebView2 自身恢复；对它们做全局重载会打断正在正常运行的页面
      return Action::None;
  }
}

// 环境的 BrowserProcessExited 事件。exitKind 取 COREWEBVIEW2_BROWSER_PROCESS_EXIT_KIND：
// 0 NORMAL / 1 FAILED。正常关闭（应用退出、环境被销毁）也会触发，不能单凭这个事件就重建。
inline Action onBrowserProcessExited(State& s, int exitKind) {
  if (s.closing) return Action::None;
  if (exitKind == 0) return Action::None;  // 正常关闭：不当作崩溃
  s.browserLost = true;
  return Action::Rebuild;
}

// 是否真正执行重建：去重（乱序的第二个事件不能触发第二次重建）+ 时间窗口内的次数上限。
// 另外要求 browserLost 已置位——没有判定出浏览器进程故障时不允许重建，
// 避免正常关闭类事件被误当成崩溃请求。nowMs 由调用方传入单调毫秒，便于单测。
inline bool beginRebuild(State& s, uint64_t nowMs) {
  if (s.closing || s.gaveUp) return false;
  if (!s.browserLost) return false;
  if (s.rebuildPending) return false;
  // 滑出窗口的时间戳不再计数（崩溃循环仍会在窗口内触顶）
  size_t keep = 0;
  while (keep < s.rebuildStamps.size() && nowMs > s.rebuildStamps[keep] &&
         nowMs - s.rebuildStamps[keep] > s.windowMs) {
    ++keep;
  }
  if (keep) s.rebuildStamps.erase(s.rebuildStamps.begin(), s.rebuildStamps.begin() + (long)keep);
  if ((int)s.rebuildStamps.size() >= s.maxRebuildsInWindow) {
    s.gaveUp = true;
    return false;
  }
  s.rebuildPending = true;
  ++s.rebuilds;
  s.rebuildStamps.push_back(nowMs);
  return true;
}

// 用户主动重试（托盘菜单"重新启动界面"）：唯一能清除 gaveUp 的入口。
// 语义是"开启一轮新的自动恢复预算"：清空窗口内的重建时间戳，让后续故障重新按 30 分钟/2 次计。
// 手动重试本身不占用自动预算——用户点一次就该恢复完整的两次自动机会，否则"新一轮预算"名不副实；
// 防滥用的手段是 rebuildPending 去重（连点不会并发重建）与 generation 隔离，而不是扣额度。
inline bool beginUserRetry(State& s, uint64_t /*nowMs*/) {
  if (s.closing) return false;
  if (s.rebuildPending) return false;
  s.gaveUp = false;
  s.rebuildStamps.clear();
  // 用户主动重试等于承认当前控件不可用：置位后 beginRebuild 的一致性检查也成立
  s.browserLost = true;
  s.rebuildPending = true;
  ++s.rebuilds;
  return true;
}

// 重建完成：新实例从干净状态开始计（渲染重载配额恢复，浏览器故障标记清除）。
inline void finishRebuild(State& s) {
  s.rebuildPending = false;
  s.browserLost = false;
  s.renderReloads = 0;
}

// 重建失败（环境/控件创建失败）：释放占位，让下一次事件还能再试，但计数不归还。
inline void abortRebuild(State& s) { s.rebuildPending = false; }

inline const char* actionName(Action a) {
  switch (a) {
    case Action::ReloadRender: return "reload-render";
    case Action::Rebuild: return "rebuild";
    default: return "none";
  }
}

// 故障类型名（日志用）
inline const char* kindName(int kind) {
  switch (kind) {
    case 0: return "browser-exited";
    case 1: return "render-exited";
    case 2: return "render-unresponsive";
    case 3: return "frame-render-exited";
    case 4: return "utility-exited";
    case 5: return "sandbox-helper-exited";
    case 6: return "gpu-exited";
    case 7: return "ppapi-plugin-exited";
    case 8: return "ppapi-broker-exited";
    case 9: return "unknown-exited";
    default: return "other";
  }
}

} // namespace recovery
} // namespace mt