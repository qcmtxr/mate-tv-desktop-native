// 故障恢复策略单测：只测纯逻辑状态机（src/host/recovery_policy.h），不依赖 WebView2。
// 覆盖用户验收矩阵里能脱离 GUI 验证的部分：类型分级、事件乱序去重、重试上限、关闭失效。
#include <cstdio>
#include <string>

#include "host/recovery_policy.h"

namespace rec = mt::recovery;

static int g_fail = 0;
static int g_pass = 0;

// 重建判定需要单调时间：默认给一个固定时刻，窗口相关用例显式传时间
static bool begin(rec::State& s, uint64_t nowMs = 1000) { return rec::beginRebuild(s, nowMs); }

static void check(bool ok, const std::string& what) {
  if (ok) {
    ++g_pass;
  } else {
    ++g_fail;
    std::printf("FAIL %s\n", what.c_str());
  }
}

static void checkEq(const char* got, const char* want, const std::string& what) {
  const bool ok = std::string(got) == std::string(want);
  if (!ok) std::printf("     got=%s want=%s\n", got, want);
  check(ok, what);
}

// kind 常量（与 COREWEBVIEW2_PROCESS_FAILED_KIND 对齐）
enum { K_BROWSER = 0, K_RENDER = 1, K_UNRESPONSIVE = 2, K_FRAME = 3, K_UTILITY = 4,
       K_SANDBOX = 5, K_GPU = 6, K_PPAPI = 7, K_BROKER = 8, K_UNKNOWN = 9 };
enum { EXIT_NORMAL = 0, EXIT_FAILED = 1 };

// ProcessFailed(BROWSER_EXITED) 先到，BrowserProcessExited 后到：只重建一次
static void case_ordered() {
  rec::State s;
  checkEq(rec::actionName(rec::onProcessFailed(s, K_BROWSER)), "rebuild", "ordered: ProcessFailed wants rebuild");
  check(begin(s), "ordered: first rebuild accepted");
  checkEq(rec::actionName(rec::onBrowserProcessExited(s, EXIT_FAILED)), "rebuild", "ordered: env event also wants rebuild");
  check(!begin(s), "ordered: duplicate rebuild deduplicated");
  check(s.rebuilds == 1, "ordered: rebuild count stays 1");
  rec::finishRebuild(s);
  check(!s.browserLost && !s.rebuildPending, "ordered: state cleared after rebuild");
}

// BrowserProcessExited 先到，ProcessFailed(BROWSER_EXITED) 后到：同样只重建一次
static void case_reversed() {
  rec::State s;
  checkEq(rec::actionName(rec::onBrowserProcessExited(s, EXIT_FAILED)), "rebuild", "reversed: env event wants rebuild");
  check(begin(s), "reversed: rebuild accepted");
  checkEq(rec::actionName(rec::onProcessFailed(s, K_BROWSER)), "rebuild", "reversed: ProcessFailed also wants rebuild");
  check(!begin(s), "reversed: duplicate deduplicated");
  check(s.rebuilds == 1, "reversed: rebuild count stays 1");
}

// 两个事件同时到达但都没有 pending 时，也不能依赖顺序产生两次重建
static void case_same_time() {
  rec::State s;
  (void)rec::onProcessFailed(s, K_BROWSER);
  (void)rec::onBrowserProcessExited(s, EXIT_FAILED);
  check(begin(s), "same-time: first accepted");
  check(!begin(s), "same-time: second refused");
  check(s.rebuilds == 1, "same-time: single rebuild");
}

// BrowserProcessExited 单独出现且为正常关闭：不是崩溃
static void case_normal_exit_alone() {
  rec::State s;
  checkEq(rec::actionName(rec::onBrowserProcessExited(s, EXIT_NORMAL)), "none", "normal-exit: no recovery");
  check(!s.browserLost, "normal-exit: browserLost untouched");
  check(!begin(s), "normal-exit: no rebuild scheduled");
}

// 正常关闭事件的迟到：即便随后有 ProcessFailed，只要 closing 也不能恢复
static void case_normal_then_failed() {
  rec::State s;
  (void)rec::onBrowserProcessExited(s, EXIT_NORMAL);
  checkEq(rec::actionName(rec::onProcessFailed(s, K_BROWSER)), "rebuild", "normal-then-failed: real crash still recovers");
}

static void case_render() {
  rec::State s;
  checkEq(rec::actionName(rec::onProcessFailed(s, K_RENDER)), "reload-render", "render: reload");
  checkEq(rec::actionName(rec::onProcessFailed(s, K_UNRESPONSIVE)), "reload-render", "unresponsive: reload");
  checkEq(rec::actionName(rec::onProcessFailed(s, K_RENDER)), "none", "render: capped at 2 reloads");
  check(s.renderReloads == 2, "render: reload counter == max");
  check(s.rebuilds == 0, "render: never rebuilds the environment");
}

// 重建完成后渲染重载配额恢复，但总重建次数不归还
static void case_render_quota_reset() {
  rec::State s;
  (void)rec::onProcessFailed(s, K_RENDER);
  (void)rec::onProcessFailed(s, K_RENDER);
  checkEq(rec::actionName(rec::onProcessFailed(s, K_RENDER)), "none", "quota: exhausted before rebuild");
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(begin(s), "quota: rebuild accepted");
  rec::finishRebuild(s);
  checkEq(rec::actionName(rec::onProcessFailed(s, K_RENDER)), "reload-render", "quota: restored after rebuild");
  check(s.rebuilds == 1, "quota: rebuild count not restored");
}

// 浏览器进程已死时，渲染进程事件不得再对旧控件做 Reload
static void case_render_after_browser_lost() {
  rec::State s;
  (void)rec::onProcessFailed(s, K_BROWSER);
  checkEq(rec::actionName(rec::onProcessFailed(s, K_RENDER)), "none", "browser-lost: no render reload on dead env");
  check(s.renderReloads == 0, "browser-lost: render counter untouched");
}

// Frame / GPU / Utility / Sandbox / PPAPI / Unknown：只记录
static void case_non_fatal_kinds() {
  const int kinds[] = {K_FRAME, K_UTILITY, K_SANDBOX, K_GPU, K_PPAPI, K_BROKER, K_UNKNOWN};
  for (int k : kinds) {
    rec::State s;
    const std::string name = std::string("kind ") + rec::kindName(k);
    checkEq(rec::actionName(rec::onProcessFailed(s, k)), "none", name + ": no global recovery");
    check(!s.browserLost && s.renderReloads == 0 && s.rebuilds == 0, name + ": no state change");
  }
}

// 用户主动关闭：此后所有入口失效
static void case_closing() {
  rec::State s;
  s.closing = true;
  checkEq(rec::actionName(rec::onProcessFailed(s, K_BROWSER)), "none", "closing: ProcessFailed ignored");
  checkEq(rec::actionName(rec::onProcessFailed(s, K_RENDER)), "none", "closing: render ignored");
  checkEq(rec::actionName(rec::onBrowserProcessExited(s, EXIT_FAILED)), "none", "closing: env event ignored");
  check(!begin(s), "closing: rebuild refused");
  check(!s.browserLost, "closing: state untouched");
}

// 崩溃循环：同一窗口内达到上限后明确失败，不再尝试
static void case_retry_limit() {
  rec::State s;
  uint64_t now = 10000;
  for (int i = 0; i < s.maxRebuildsInWindow; ++i) {
    ++now;
    (void)rec::onProcessFailed(s, K_BROWSER);
    check(begin(s, now), "limit: rebuild #" + std::to_string(i + 1) + " accepted");
    rec::finishRebuild(s);
  }
  now += 100;
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(!begin(s, now), "limit: rebuild refused after max");
  check(s.gaveUp, "limit: gaveUp latched");
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(!begin(s, now), "limit: stays refused");
  check(s.rebuilds == s.maxRebuildsInWindow, "limit: counter frozen at max");
}

// 上限按时间窗口滚动：窗口外的旧记录不再占配额，长时间运行后的偶发崩溃仍可恢复
static void case_window_rolls() {
  rec::State s;
  uint64_t now = 10000;
  for (int i = 0; i < s.maxRebuildsInWindow; ++i) {
    ++now;
    (void)rec::onProcessFailed(s, K_BROWSER);
    check(begin(s, now), "window: rebuild #" + std::to_string(i + 1) + " accepted");
    rec::finishRebuild(s);
  }
  // 窗口内再来一次：拒绝（这是崩溃循环，不是偶发）
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(!begin(s, now + 60000), "window: refused inside window");
  check(s.gaveUp, "window: gaveUp inside window");

  // 崩溃循环被抑制后，用户重启应用才会清空状态；这里验证窗口滑动的纯逻辑
  rec::State s2;
  uint64_t t = 1000;
  for (int i = 0; i < s2.maxRebuildsInWindow; ++i) {
    ++t;
    (void)rec::onProcessFailed(s2, K_BROWSER);
    check(begin(s2, t), "window: first round #" + std::to_string(i + 1) + " accepted");
    rec::finishRebuild(s2);
  }
  t += s2.windowMs + 1;  // 越过整个窗口
  (void)rec::onProcessFailed(s2, K_BROWSER);
  check(begin(s2, t), "window: allowed again after window rolls");
  check(!s2.gaveUp, "window: gaveUp not latched after roll");
  rec::finishRebuild(s2);
  check(s2.rebuilds == s2.maxRebuildsInWindow + 1, "window: total counter keeps growing");
  // 时间戳只保留窗口内的（2 次旧记录已滑出，只剩刚加的这一条）
  check(s2.rebuildStamps.size() == 1, "window: stale stamps pruned");
}

// 重建失败：释放占位，允许再来一次，但计数不归还
static void case_abort() {
  rec::State s;
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(begin(s), "abort: first accepted");
  rec::abortRebuild(s);
  check(!s.rebuildPending, "abort: pending cleared");
  check(s.browserLost, "abort: failure flag kept until a rebuild actually succeeds");
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(begin(s), "abort: retry accepted");
  check(s.rebuilds == 2, "abort: count keeps growing");
  rec::abortRebuild(s);
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(!begin(s), "abort: third attempt refused");
  check(s.gaveUp, "abort: gaveUp after persistent failure");
}

// 用户主动重试：唯一能清除 gaveUp 的入口，且必须重置窗口预算
static void case_user_retry() {
  rec::State s;
  const uint64_t t0 = 1000;
  for (int i = 0; i < 2; ++i) {
    (void)rec::onProcessFailed(s, K_BROWSER);
    check(begin(s, t0 + (uint64_t)i * 10), "user-retry: auto rebuild accepted");
    rec::finishRebuild(s);
  }
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(!begin(s, t0 + 30), "user-retry: auto budget exhausted");
  check(s.gaveUp, "user-retry: gaveUp latched");

  // 重试进行中不允许再次重试（托盘连点不会并发重建）
  check(rec::beginUserRetry(s, t0 + 40), "user-retry: first request accepted");
  check(!s.gaveUp, "user-retry: gaveUp cleared");
  check(s.rebuildPending, "user-retry: pending set");
  check(!rec::beginUserRetry(s, t0 + 41), "user-retry: duplicate request refused while pending");
  check(s.rebuildStamps.empty(), "user-retry: manual retry does not consume the auto budget");
  check(!begin(s, t0 + 42), "user-retry: auto rebuild blocked while the manual one is pending");

  // 重试成功后拿到的是一整轮新预算（两次自动重建），不是一次
  rec::finishRebuild(s);
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(begin(s, t0 + 50), "user-retry: new budget slot 1");
  rec::finishRebuild(s);
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(begin(s, t0 + 60), "user-retry: new budget slot 2");
  rec::finishRebuild(s);
  (void)rec::onProcessFailed(s, K_BROWSER);
  check(!begin(s, t0 + 70), "user-retry: new budget also caps at 2");
  check(s.gaveUp, "user-retry: gaveUp again after the new budget is spent");

  // 关闭后重试必须失效
  rec::State c;
  for (int i = 0; i < 2; ++i) {
    (void)rec::onProcessFailed(c, K_BROWSER);
    (void)begin(c, t0 + (uint64_t)i * 10);
    rec::finishRebuild(c);
  }
  (void)rec::onProcessFailed(c, K_BROWSER);
  check(!begin(c, t0 + 20), "user-retry: closing case exhausted the budget");
  check(c.gaveUp, "user-retry: closing case reached gaveUp");
  c.closing = true;
  check(!rec::beginUserRetry(c, t0 + 30), "user-retry: refused after closing");
  check(c.gaveUp, "user-retry: closing does not clear the give-up latch");
}

int main() {
  case_ordered();
  case_reversed();
  case_same_time();
  case_normal_exit_alone();
  case_normal_then_failed();
  case_render();
  case_render_quota_reset();
  case_render_after_browser_lost();
  case_non_fatal_kinds();
  case_closing();
  case_retry_limit();
  case_window_rolls();
  case_abort();
  case_user_retry();
  std::printf("recovery_policy: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}