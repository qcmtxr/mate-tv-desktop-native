#pragma once
// Layer 0 — Common: 跨层共享的协议常量（窗口消息号、虚拟主机名、来源校验前缀）。
// 这些是"约定"，不属于任何一层，因此放在最底层共享。
#include <windows.h>

namespace mt {

// 宿主窗口消息
constexpr UINT WM_MT_JS_PUMP   = WM_APP + 0x20;  // 运行时任务泵（Native → ScriptRuntime）
constexpr UINT WM_MT_TRAY      = WM_APP + 1;     // 托盘图标回调
constexpr UINT WM_MT_ACTIVATE  = WM_APP + 2;     // 第二实例激活信号
constexpr UINT WM_MT_QUIT      = WM_APP + 3;     // 退出请求（统一在消息循环中做拆除）
constexpr UINT WM_MT_WEBVIEW_REBUILD = WM_APP + 4;  // 重建 WebView2 环境与控件（浏览器进程退出后）
constexpr UINT WM_MT_WEBVIEW_RETRY   = WM_APP + 5;  // 用户主动恢复界面（与托盘菜单走同一个入口，供测试驱动）

// 定时器
constexpr UINT_PTR IDT_JS_TIMER = 0x7101;
// 多帧取证占用 IDT_VERIFY_CAPTURE + 0..3，必须与下面其它 ID 保持间隔
// （0x7202 紧邻兜底显示 ID，曾把第二个帧定时器当成兜底定时器处理）
constexpr UINT_PTR IDT_VERIFY_CAPTURE = 0x7210;
constexpr UINT_PTR IDT_VERIFY_EXIT   = 0x7209;
// 首屏显示兜底：骨架信号与导航完成都没到时，最迟在此刻显示窗口，避免无限等待
constexpr UINT_PTR IDT_BOOT_SHOW_FALLBACK = 0x7203;
constexpr UINT kBootShowFallbackMs = 3500;

// 窗口
constexpr const wchar_t* kWindowClassName = L"MateTVDesktopWnd";

// Web 层来源校验：仅接受来自虚拟主机的主框架消息
constexpr const char* kWebOriginPrefix = "https://matetv.local/";
constexpr const wchar_t* kVirtualHostName = L"matetv.local";
constexpr const wchar_t* kWebIndexUrl = L"https://matetv.local/index.html";

// 自定义协议
constexpr const char* kWallpaperScheme = "matetv-wallpaper";
constexpr const char* kIconScheme = "matetv-icon";

} // namespace mt
