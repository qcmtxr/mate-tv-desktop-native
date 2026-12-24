#pragma once
// Layer 0 — Common: 最小文件读写原语。
// Host 层（SystemManager）与 ScriptRuntime 层（ModuleLoader）共用，避免重复实现。
#include "common.h"
#include <string>
#include <vector>
#include <algorithm>

namespace mt {

inline std::wstring normalizeSlashes(std::wstring p) {
  std::replace(p.begin(), p.end(), L'/', L'\\');
  return p;
}

// 长路径前缀（>240 字符时 Win32 API 需要 \\?\ 前缀）
inline std::wstring fsLongPath(const std::wstring& p) {
  std::wstring n = normalizeSlashes(p);
  if (n.rfind(L"\\\\?\\", 0) == 0) return n;
  if (n.size() > 240 && n.size() > 1 && n[1] == L':') return L"\\\\?\\" + n;
  return n;
}

inline bool readFileBytes(const std::wstring& path, std::vector<uint8_t>& out) {
  out.clear();
  HANDLE h = CreateFileW(fsLongPath(path).c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER sz{};
  if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < (512LL << 20)) {
    out.resize((size_t)sz.QuadPart);
    size_t total = 0;
    while (total < out.size()) {
      DWORD rd = 0;
      DWORD chunk = (DWORD)std::min<size_t>(out.size() - total, 1 << 20);
      if (!ReadFile(h, out.data() + total, chunk, &rd, nullptr) || rd == 0) break;
      total += rd;
    }
    out.resize(total);
  }
  CloseHandle(h);
  return true;
}

inline bool readTextFile(const std::wstring& path, std::string& out) {
  std::vector<uint8_t> bytes;
  if (!readFileBytes(path, bytes)) { out.clear(); return false; }
  out.assign((const char*)bytes.data(), bytes.size());
  return true;
}

inline bool writeFileBytes(const std::wstring& path, const uint8_t* data, size_t len) {
  HANDLE h = CreateFileW(fsLongPath(path).c_str(), GENERIC_WRITE, 0, nullptr,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  size_t total = 0;
  bool ok = true;
  while (total < len) {
    DWORD wr = 0;
    DWORD chunk = (DWORD)std::min<size_t>(len - total, 1 << 20);
    if (!WriteFile(h, data + total, chunk, &wr, nullptr) || !wr) { ok = false; break; }
    total += wr;
  }
  CloseHandle(h);
  return ok;
}

inline bool fileExists(const std::wstring& path) {
  return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline bool isDirectory(const std::wstring& path) {
  DWORD a = GetFileAttributesW(path.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

} // namespace mt
