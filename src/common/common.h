#pragma once
// Layer 0 — Common: 与业务无关的最小共享原语（字符串转换、日志、计时）。
// 本层不依赖 Host / ScriptRuntime / Bridge 任何一层。
#include <windows.h>
#include <string>
#include <vector>
#include <mutex>
#include <deque>
#include <functional>
#include <atomic>
#include <cstdio>
#include <chrono>

namespace mt {

inline std::wstring utf8ToWide(const std::string& s) {
  if (s.empty()) return L"";
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  if (n <= 0) return L"";
  std::wstring out(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n);
  return out;
}

inline std::string wideToUtf8(const std::wstring& w) {
  if (w.empty()) return "";
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return "";
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), out.data(), n, nullptr, nullptr);
  return out;
}

inline std::wstring toLowerW(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

// ANSI 版本：只给日志系统自身用（CreateDirectoryA / fopen 需要 ANSI 路径字节），
// 不要把返回值交给 JS。
inline std::string envStrAnsi(const char* name) {
  char buf[2048];
  DWORD n = GetEnvironmentVariableA(name, buf, (DWORD)sizeof(buf));
  if (!n || n >= sizeof(buf)) return "";
  return std::string(buf, n);
}

// 环境变量按 UTF-16 读取再转 UTF-8：GetEnvironmentVariableA 返回的是 ANSI 字节，
// 直接交给 JS 时，非 ASCII 内容（中文用户名/路径）会被当作 UTF-8 解析成乱码。
inline std::string envStr(const char* name) {
  wchar_t buf[2048];
  DWORD n = GetEnvironmentVariableW(utf8ToWide(name).c_str(), buf, 2048);
  if (!n || n >= 2048) return "";
  return wideToUtf8(std::wstring(buf, n));
}

inline uint64_t nowMs() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

// 启动时间线的统一零点：第一次调用即 main 入口（由 main.cpp 首先调用）。
// 仅用于启动阶段埋点与日志对齐，不参与任何逻辑判断。
inline uint64_t bootStartMs() {
  static const uint64_t t0 = nowMs();
  return t0;
}

inline void logLine(const std::string& line) {
  OutputDebugStringA((line + "\n").c_str());
  static std::mutex mu;
  std::lock_guard<std::mutex> lk(mu);
  static FILE* fp = [] {
    char p[MAX_PATH];
    std::string dir = envStrAnsi("LOCALAPPDATA");
    if (dir.empty()) dir = ".";
    else dir += "\\MateTVDesktop";
    CreateDirectoryA(dir.c_str(), nullptr);
    snprintf(p, sizeof(p), "%s\\native-host.log", dir.c_str());
    return fopen(p, "ab");
  }();
  if (fp) {
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(fp, "[%02d:%02d:%02d.%03d] %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, line.c_str());
    fflush(fp);
  }
}

} // namespace mt
