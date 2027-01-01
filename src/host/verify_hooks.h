#pragma once
// 视觉验证钩子：仅在 MATE_VERIFY_SHOT / MATE_VERIFY_SHOTS 环境变量存在时被 WebViewHost 调用，生产路径不进入。
// 2026-01-01 从 webview_host.cpp 拆出；定时器与 HWND 相关的调度仍留在 WebViewHost。
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include "WebView2.h"

namespace mt {
namespace verify {
// MATE_VERIFY_SHOT 是否设置（单帧模式）
bool singleShotRequested();
// 任一视觉验证抓帧模式被请求（MATE_VERIFY_SHOT 或 MATE_VERIFY_SHOTS）：
// 用于关闭 WebView2 的遮挡降频 / 后台节流，让抓帧时机不受窗口是否被遮挡影响
bool requested();
// MATE_VERIFY_SHOT 的路径（UTF-8 环境变量 → 宽字符）；未设置为空串
std::wstring singleShotPath();
// MATE_VERIFY_SHOTS="path@0;path@450" -> [(路径, 相对导航完成的偏移 ms)]，最多 4 个；
// rebuilds > 0 时在扩展名前追加 "_rN"（重建后的取证另存，不覆盖故障前的首屏帧）
std::vector<std::pair<std::wstring, uint32_t>> parseShotSpec(int rebuilds);
// 抓一帧到 path（CapturePreview -> PNG）；完成后执行 DOM 报告脚本，JSON 写到 path.json 并打 [verify] dom report 日志；
// MATE_VERIFY_EXIT 设置时在完成 / 失败后调用 quitHandler
void captureTo(ICoreWebView2* webview, const std::wstring& path, const std::function<void()>& quitHandler);
}  // namespace verify
}  // namespace mt
