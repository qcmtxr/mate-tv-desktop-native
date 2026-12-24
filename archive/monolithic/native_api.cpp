#include "native_api.h"
#include "common.h"
#include "js_engine.h"
#include "png_util.h"
#include "host_hooks.h"

#include <windowsx.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commdlg.h>
#include <shlwapi.h>
#include <bcrypt.h>
#include <winhttp.h>
#include <algorithm>
#include <map>
#include <set>
#include <thread>
#include <cstring>

#pragma comment(lib, "winhttp.lib")

namespace mt {

static JsEngine* J() { return g_js; }
static JSContext* C() { return g_js->ctx; }

static std::wstring argStrW(int argc, JSValueConst* argv, int i) {
  if (i >= argc) return L"";
  const char* s = JS_ToCString(C(), argv[i]);
  std::wstring w = s ? utf8ToWide(s) : L"";
  if (s) JS_FreeCString(C(), s);
  return w;
}
static std::string argStr(int argc, JSValueConst* argv, int i) {
  if (i >= argc) return "";
  const char* s = JS_ToCString(C(), argv[i]);
  std::string r = s ? s : "";
  if (s) JS_FreeCString(C(), s);
  return r;
}

// ---------- Paths & FS ----------
static std::wstring normalizeWinPath(std::wstring p) {
  std::replace(p.begin(), p.end(), L'/', L'\\');
  return p;
}

static std::wstring fsPathForApi(const std::wstring& p) {
  std::wstring n = normalizeWinPath(p);
  if (n.rfind(L"\\\\?\\", 0) == 0) return n;
  if (n.size() > 240 && n[1] == L':') return L"\\\\?\\" + n;
  return n;
}

static std::vector<uint8_t> readFileBytes(const std::wstring& path) {
  std::vector<uint8_t> out;
  HANDLE h = CreateFileW(fsPathForApi(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return out;
  LARGE_INTEGER sz{};
  if (GetFileSizeEx(h, &sz) && sz.QuadPart >= 0 && sz.QuadPart < (512LL << 20)) {
    out.resize((size_t)sz.QuadPart);
    size_t total = 0;
    while (total < out.size()) {
      DWORD rd = 0;
      if (!ReadFile(h, out.data() + total, (DWORD)std::min<size_t>(out.size() - total, 1 << 20), &rd, nullptr) || rd == 0) break;
      total += rd;
    }
    out.resize(total);
  }
  CloseHandle(h);
  return out;
}

static JSValue jsFsRead(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  auto b = readFileBytes(argStrW(argc, argv, 0));
  if (b.empty()) {
    // Distinguish empty file vs missing file: check existence
    if (GetFileAttributesW(argStrW(argc, argv, 0).c_str()) == INVALID_FILE_ATTRIBUTES) return JS_NULL;
  }
  return J()->toUint8Array(b.data(), b.size());
}

static JSValue jsFsReadUtf8(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = argStrW(argc, argv, 0);
  HANDLE h = CreateFileW(fsPathForApi(p).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return JS_NULL;
  LARGE_INTEGER sz{}; GetFileSizeEx(h, &sz);
  if (sz.QuadPart < 0 || sz.QuadPart > (64LL << 20)) { CloseHandle(h); return JS_NULL; }
  std::vector<uint8_t> buf((size_t)sz.QuadPart);
  DWORD rd = 0; ReadFile(h, buf.data(), (DWORD)buf.size(), &rd, nullptr); CloseHandle(h);
  buf.resize(rd);
  return JS_NewStringLen(c, (const char*)buf.data(), buf.size());
}

static JSValue jsFsWrite(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = argStrW(argc, argv, 0);
  std::vector<uint8_t> bytes;
  if (JS_IsString(argv[1])) {
    const char* s = JS_ToCString(c, argv[1]);
    std::string u = s ? s : "";
    if (s) JS_FreeCString(c, s);
    bytes.assign(u.begin(), u.end());
  } else if (!J()->readBytes(argv[1], bytes)) {
    return JS_NewBool(c, false);
  }
  // Create parent directory chain
  std::wstring dir = p;
  for (size_t i = dir.size(); i > 0; i--) {
    if (dir[i - 1] == L'\\' || dir[i - 1] == L'/') { dir.resize(i - 1); break; }
  }
  if (!dir.empty() && dir.rfind(L"\\\\?\\", 0) != 0) {
    // recursive mkdir via SHCreateDirectoryExW
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
  }
  HANDLE h = CreateFileW(fsPathForApi(p).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return JS_NewBool(c, false);
  size_t total = 0;
  while (total < bytes.size()) {
    DWORD wr = 0;
    DWORD chunk = (DWORD)std::min<size_t>(bytes.size() - total, 1 << 20);
    if (!WriteFile(h, bytes.data() + total, chunk, &wr, nullptr) || !wr) { CloseHandle(h); return JS_NewBool(c, false); }
    total += wr;
  }
  CloseHandle(h);
  return JS_NewBool(c, true);
}

static JSValue jsFsExists(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  DWORD a = GetFileAttributesW(argStrW(argc, argv, 0).c_str());
  return JS_NewBool(c, a != INVALID_FILE_ATTRIBUTES);
}

static uint64_t fileTimeToMs(const FILETIME& ft) {
  ULARGE_INTEGER u{ft.dwLowDateTime, ft.dwHighDateTime};
  return (u.QuadPart >= 116444736000000000ULL) ? (u.QuadPart - 116444736000000000ULL) / 10000ULL : 0;
}

static JSValue jsFsStat(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = argStrW(argc, argv, 0);
  DWORD attr = GetFileAttributesW(p.c_str());
  if (attr == INVALID_FILE_ATTRIBUTES) return JS_NULL;
  bool isDir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
  JSValue obj = JS_NewObject(c);
  uint64_t mtime = 0, size = 0;
  HANDLE h = CreateFileW(fsPathForApi(p).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h != INVALID_HANDLE_VALUE) {
    BY_HANDLE_FILE_INFORMATION bi{};
    if (GetFileInformationByHandle(h, &bi)) {
      mtime = fileTimeToMs(bi.ftLastWriteTime);
      size = ((uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
    }
    CloseHandle(h);
  }
  JS_SetPropertyStr(c, obj, "size", JS_NewInt64(c, (int64_t)size));
  JS_SetPropertyStr(c, obj, "mtimeMs", JS_NewFloat64(c, (double)mtime));
  JS_SetPropertyStr(c, obj, "isDir", JS_NewBool(c, isDir));
  JS_SetPropertyStr(c, obj, "isFile", JS_NewBool(c, !isDir));
  JS_SetPropertyStr(c, obj, "attr", JS_NewUint32(c, attr));
  return obj;
}

static JSValue jsFsReaddir(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = argStrW(argc, argv, 0);
  WIN32_FIND_DATAW fd{};
  HANDLE hf = FindFirstFileW((normalizeWinPath(p) + L"\\*").c_str(), &fd);
  JSValue arr = JS_NewArray(c);
  uint32_t idx = 0;
  if (hf == INVALID_HANDLE_VALUE) return arr;
  do {
    std::wstring name = fd.cFileName;
    if (name == L"." || name == L"..") continue;
    bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (argc > 1 && JS_ToBool(c, argv[1])) {
      JSValue o = JS_NewObject(c);
      JS_SetPropertyStr(c, o, "name", JS_NewStringLen(c, wideToUtf8(name).c_str(), wideToUtf8(name).size()));
      JS_SetPropertyStr(c, o, "isDir", JS_NewBool(c, isDir));
      JS_SetPropertyStr(c, o, "isFile", JS_NewBool(c, !isDir));
      JS_SetPropertyUint32(c, arr, idx++, o);
    } else {
      std::string u = wideToUtf8(name);
      JS_SetPropertyUint32(c, arr, idx++, JS_NewStringLen(c, u.c_str(), u.size()));
    }
  } while (FindNextFileW(hf, &fd));
  FindClose(hf);
  return arr;
}

static JSValue jsFsMkdirp(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = normalizeWinPath(argStrW(argc, argv, 0));
  while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
  if (!p.empty()) SHCreateDirectoryExW(nullptr, p.c_str(), nullptr);
  DWORD a = GetFileAttributesW(p.c_str());
  return JS_NewBool(c, a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY));
}

static JSValue jsFsRename(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  BOOL ok = MoveFileExW(argStrW(argc, argv, 0).c_str(), argStrW(argc, argv, 1).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  return JS_NewBool(c, ok != 0);
}

static bool removeTreeW(const std::wstring& path, int depth) {
  if (depth > 32) return false;
  DWORD attr = GetFileAttributesW(path.c_str());
  if (attr == INVALID_FILE_ATTRIBUTES) return true;
  if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return DeleteFileW(path.c_str()) != 0;
  }
  WIN32_FIND_DATAW fd{};
  HANDLE hf = FindFirstFileW((path + L"\\*").c_str(), &fd);
  if (hf != INVALID_HANDLE_VALUE) {
    do {
      std::wstring name = fd.cFileName;
      if (name == L"." || name == L"..") continue;
      if (!removeTreeW(path + L"\\" + name, depth + 1)) { /* continue best-effort */ }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
  }
  SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
  return RemoveDirectoryW(path.c_str()) != 0;
}

static JSValue jsFsRm(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  return JS_NewBool(c, removeTreeW(normalizeWinPath(argStrW(argc, argv, 0)), 0));
}

static std::string canonicalPathW(const std::wstring& p) {
  HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return "";
  wchar_t buf[4096];
  DWORD n = GetFinalPathNameByHandleW(h, buf, 4096, FILE_NAME_NORMALIZED);
  CloseHandle(h);
  if (!n || n >= 4096) return "";
  std::wstring out(buf, n);
  if (out.rfind(L"\\\\?\\UNC\\", 0) == 0) out = L"\\\\" + out.substr(8);
  else if (out.rfind(L"\\\\?\\", 0) == 0) out = out.substr(4);
  return wideToUtf8(out);
}

static JSValue jsFsRealpath(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::string r = canonicalPathW(argStrW(argc, argv, 0));
  if (r.empty()) return JS_NULL;
  return JS_NewStringLen(c, r.c_str(), r.size());
}

static JSValue jsFsReadlink(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = argStrW(argc, argv, 0);
  DWORD attr = GetFileAttributesW(p.c_str());
  if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) return JS_NULL;
  std::string r = canonicalPathW(p);
  if (r.empty()) return JS_NULL;
  return JS_NewStringLen(c, r.c_str(), r.size());
}

static JSValue jsFsCopy(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  return JS_NewBool(c, CopyFileW(argStrW(argc, argv, 0).c_str(), argStrW(argc, argv, 1).c_str(), FALSE) != 0);
}

// ---------- Env / System info ----------
static JSValue jsGetEnv(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::string v = envStr(argStr(argc, argv, 0).c_str());
  if (v.empty()) return JS_UNDEFINED;
  return JS_NewStringLen(c, v.c_str(), v.size());
}

static JSValue jsHostname(JSContext* c, JSValueConst, int, JSValueConst*) {
  wchar_t b[256]; DWORD n = 256;
  GetComputerNameW(b, &n);
  std::string u = wideToUtf8(std::wstring(b, n));
  return JS_NewStringLen(c, u.c_str(), u.size());
}
static JSValue jsUsername(JSContext* c, JSValueConst, int, JSValueConst*) {
  wchar_t b[256]; DWORD n = 256;
  GetUserNameW(b, &n);
  if (n > 0) n--;
  std::string u = wideToUtf8(std::wstring(b, n));
  return JS_NewStringLen(c, u.c_str(), u.size());
}

// ---------- Registry & shell helpers ----------
static HKEY hkeyFromNum(JSValueConst v) {
  int64_t x = 0; JS_ToInt64(C(), &x, v);
  return (HKEY)(uintptr_t)(uint64_t)x;
}

static JSValue jsRegGetValue(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  HKEY root = hkeyFromNum(argv[0]);
  std::wstring sub = argStrW(argc, argv, 1);
  std::wstring val = argStrW(argc, argv, 2);
  wchar_t buf[1042]; DWORD cb = sizeof(buf); DWORD type = 0;
  LONG r = RegGetValueW(root, sub.empty() ? nullptr : sub.c_str(), val.empty() ? nullptr : val.c_str(),
                        RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, &type, buf, &cb);
  if (r != ERROR_SUCCESS) return JS_NULL;
  std::wstring s(buf);
  while (!s.empty() && s.back() == L'\0') s.pop_back();
  std::string u = wideToUtf8(s);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

static JSValue jsRegEnumSubKeys(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  HKEY root = hkeyFromNum(argv[0]);
  std::wstring sub = argStrW(argc, argv, 1);
  int maxCount = argc > 2 ? 600 : 600; JS_ToInt32(c, &maxCount, argv[2]);
  HKEY h = nullptr;
  JSValue arr = JS_NewArray(c);
  if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
    if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return arr;
  }
  uint32_t idx = 0;
  for (int i = 0; i < maxCount; i++) {
    wchar_t name[256]; DWORD len = 255;
    LONG r = RegEnumKeyExW(h, (DWORD)i, name, &len, nullptr, nullptr, nullptr, nullptr);
    if (r != ERROR_SUCCESS) break;
    std::string u = wideToUtf8(std::wstring(name, len));
    JS_SetPropertyUint32(c, arr, idx++, JS_NewStringLen(c, u.c_str(), u.size()));
  }
  RegCloseKey(h);
  return arr;
}

static JSValue jsAnsiToUtf8(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::vector<uint8_t> b;
  J()->readBytes(argv[0], b);
  if (b.empty()) return JS_NewStringLen(c, "", 0);
  int n = MultiByteToWideChar(CP_ACP, 0, (const char*)b.data(), (int)b.size(), nullptr, 0);
  std::wstring w(n > 0 ? n : 0, L'\0');
  if (n > 0) MultiByteToWideChar(CP_ACP, 0, (const char*)b.data(), (int)b.size(), w.data(), n);
  while (!w.empty() && w.back() == L'\0') w.pop_back();
  std::string u = wideToUtf8(w);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

static JSValue jsExpandEnv(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring in = argStrW(argc, argv, 0);
  wchar_t out[2048];
  DWORD n = ExpandEnvironmentStringsW(in.c_str(), out, 2048);
  std::wstring r = (n > 0 && n < 2048) ? std::wstring(out) : in;
  std::string u = wideToUtf8(r);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

static JSValue jsFolderPath(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  int csidl = 0; JS_ToInt32(c, &csidl, argv[0]);
  wchar_t buf[MAX_PATH]{};
  if (SHGetFolderPathW(nullptr, csidl, nullptr, 0, buf) != S_OK) return JS_NULL;
  std::string u = wideToUtf8(buf);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

static JSValue jsPidlToPath(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::vector<uint8_t> b;
  if (!J()->readBytes(argv[0], b) || b.size() < 3) return JS_NULL;
  wchar_t buf[MAX_PATH]{};
  if (!SHGetPathFromIDListW((LPCITEMIDLIST)b.data(), buf)) return JS_NULL;
  std::string u = wideToUtf8(buf);
  return JS_NewStringLen(c, u.c_str(), u.size());
}

// ---------- Icons & PNG ----------
static std::vector<uint8_t> hiconToPngBytes(HICON hicon) {
  std::vector<uint8_t> result;
  if (!hicon) return result;
  ICONINFO ii{};
  if (!GetIconInfo(hicon, &ii)) { DestroyIcon(hicon); return result; }
  HBITMAP hbm = ii.hbmColor;
  if (!hbm) {
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    DestroyIcon(hicon);
    return result;
  }
  HDC hdc = GetDC(nullptr);
  BITMAPINFO bmi{}; bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  GetDIBits(hdc, hbm, 0, 0, nullptr, &bmi, DIB_RGB_COLORS);
  int w = bmi.bmiHeader.biWidth, h = std::abs(bmi.bmiHeader.biHeight);
  if (w > 0 && h > 0 && (int64_t)w * h <= 4096LL * 4096) {
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w; bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1; bmi.bmiHeader.biBitCount = 32; bmi.bmiHeader.biCompression = BI_RGB;
    std::vector<uint8_t> pix((size_t)w * h * 4);
    if (GetDIBits(hdc, hbm, 0, (UINT)h, pix.data(), &bmi, DIB_RGB_COLORS) == (UINT)h) {
      bool anyAlpha = false;
      for (size_t i = 0; i < pix.size(); i += 4) {
        std::swap(pix[i], pix[i + 2]); // BGRA -> RGBA
        if (pix[i + 3] != 0) anyAlpha = true;
      }
      if (!anyAlpha) for (size_t i = 3; i < pix.size(); i += 4) pix[i] = 255;
      result = encodePngRgba(w, h, pix.data());
    }
  }
  ReleaseDC(nullptr, hdc);
  DeleteObject(ii.hbmColor);
  if (ii.hbmMask) DeleteObject(ii.hbmMask);
  DestroyIcon(hicon);
  return result;
}

static HICON extractIconSized(const std::wstring& file, int index, int size) {
  HICON h = nullptr; UINT id = 0;
  UINT cnt = PrivateExtractIconsW(file.c_str(), index, size, size, &h, &id, 1, 0);
  if (cnt > 0) return h;
  if (h) DestroyIcon(h);
  return nullptr;
}

static JSValue jsIconPngFor(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring file = argStrW(argc, argv, 0);
  int index = 0; if (argc > 1 && !JS_IsUndefined(argv[1])) JS_ToInt32(c, &index, argv[1]);
  for (int size : {96, 48, 32}) {
    HICON h = extractIconSized(file, index, size);
    if (!h) continue;
    auto png = hiconToPngBytes(h); // destroys HICON
    if (!png.empty()) return J()->toUint8Array(png.data(), png.size());
  }
  return JS_NULL;
}

static JSValue jsShellIconLocation(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = argStrW(argc, argv, 0);
  SHFILEINFOW sfi{};
  if (!SHGetFileInfoW(p.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICONLOCATION)) return JS_NULL;
  std::string loc = wideToUtf8(sfi.szDisplayName);
  if (loc.empty()) return JS_NULL;
  JSValue o = JS_NewObject(c);
  JS_SetPropertyStr(c, o, "path", JS_NewStringLen(c, loc.c_str(), loc.size()));
  JS_SetPropertyStr(c, o, "index", JS_NewInt32(c, sfi.iIcon));
  return o;
}

static JSValue jsShellIconPng(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = argStrW(argc, argv, 0);
  bool small = argc > 1 && JS_ToBool(c, argv[1]);
  SHFILEINFOW sfi{};
  UINT flags = SHGFI_ICON | (small ? SHGFI_SMALLICON : 0);
  if (!SHGetFileInfoW(p.c_str(), 0, &sfi, sizeof(sfi), flags)) return JS_NULL;
  if (!sfi.hIcon) return JS_NULL;
  auto png = hiconToPngBytes(sfi.hIcon);
  if (png.empty()) return JS_NULL;
  return J()->toUint8Array(png.data(), png.size());
}

static JSValue jsPngEncode(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  int32_t w = 0, h = 0; JS_ToInt32(c, &w, argv[0]); JS_ToInt32(c, &h, argv[1]);
  std::vector<uint8_t> rgba;
  if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || !J()->readBytes(argv[2], rgba) || rgba.size() < (size_t)w * h * 4) return JS_NULL;
  auto png = encodePngRgba(w, h, rgba.data());
  return J()->toUint8Array(png.data(), png.size());
}

static JSValue jsMd5Hex(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::string s = argStr(argc, argv, 0);
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE h = nullptr;
  unsigned char hash[16];
  std::string out;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_MD5_ALGORITHM, nullptr, 0) == 0) {
    if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
      if (BCryptHashData(h, (PUCHAR)s.data(), (ULONG)s.size(), 0) == 0 &&
          BCryptFinishHash(h, hash, 16, 0) == 0) {
        const char* hex = "0123456789abcdef";
        out.reserve(32);
        for (int i = 0; i < 16; i++) { out.push_back(hex[hash[i] >> 4]); out.push_back(hex[hash[i] & 15]); }
      }
      BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
  }
  return JS_NewStringLen(c, out.c_str(), out.size());
}

// ---------- Window / taskbar / shell ops ----------
static HWND hwnd() { return J() ? J()->hwnd : nullptr; }

static void doSendToBottom() {
  HWND w = hwnd();
  if (w) SetWindowPos(w, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
}

static void doFillScreen() {
  HWND w = hwnd();
  if (!w) return;
  int cw = hostGetDisplayWidth(), ch = hostGetDisplayHeight();
  SetWindowPos(w, HWND_BOTTOM, 0, 0, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static JSValue jsSendToBottom(JSContext* c, JSValueConst, int, JSValueConst*) { doSendToBottom(); return JS_UNDEFINED; }
static JSValue jsFillScreen(JSContext* c, JSValueConst, int, JSValueConst*) { doFillScreen(); return JS_UNDEFINED; }

static bool appBarStateGet(uint32_t* out) {
  APPBARDATA abd{}; abd.cbSize = sizeof(APPBARDATA);
  uintptr_t r = SHAppBarMessage(ABM_GETSTATE, &abd);
  *out = (uint32_t)(r & 0xffffffffu);
  return true;
}

static JSValue jsAppBarGetState(JSContext* c, JSValueConst, int, JSValueConst*) {
  uint32_t st = 0; appBarStateGet(&st);
  return JS_NewUint32(c, st);
}

static JSValue jsAppBarSetState(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  uint32_t st = 0; JS_ToUint32(c, &st, argv[0]);
  APPBARDATA abd{}; abd.cbSize = sizeof(APPBARDATA); abd.lParam = st;
  SHAppBarMessage(ABM_SETSTATE, &abd);
  return JS_UNDEFINED;
}

static JSValue jsEnsureTaskbarVisible(JSContext* c, JSValueConst, int, JSValueConst*) {
  for (const wchar_t* cls : {L"Shell_TrayWnd", L"Shell_SrayWnd"}) {
    HWND h = FindWindowW(cls, nullptr);
    if (h && !IsWindowVisible(h)) ShowWindow(h, SW_SHOW);
  }
  return JS_UNDEFINED;
}

static JSValue jsDisplayInfo(JSContext* c, JSValueConst, int, JSValueConst*) {
  int w = hostGetDisplayWidth(), h = hostGetDisplayHeight();
  int workH = hostGetWorkAreaHeight();
  JSValue o = JS_NewObject(c);
  JS_SetPropertyStr(c, o, "taskbar", JS_NewInt32(c, std::max(0, h - workH)));
  JS_SetPropertyStr(c, o, "width", JS_NewInt32(c, w));
  JS_SetPropertyStr(c, o, "height", JS_NewInt32(c, h));
  return o;
}

static JSValue jsMinimizeWindow(JSContext* c, JSValueConst, int, JSValueConst*) { hostMinimizeWindow(); return JS_UNDEFINED; }
static JSValue jsRestoreWindow(JSContext* c, JSValueConst, int, JSValueConst*) { hostRestoreWindow(true); return JS_UNDEFINED; }
static JSValue jsRestoreWindowNoFocus(JSContext* c, JSValueConst, int, JSValueConst*) { hostRestoreWindow(false); return JS_UNDEFINED; }
static JSValue jsShowWindow(JSContext* c, JSValueConst, int, JSValueConst*) { hostShowWindow(); return JS_UNDEFINED; }
static JSValue jsFocusWindow(JSContext* c, JSValueConst, int, JSValueConst*) { SetForegroundWindow(hwnd()); SetFocus(hwnd()); return JS_UNDEFINED; }

static JSValue jsIsMinimized(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewBool(c, IsIconic(hwnd()) != 0); }
static JSValue jsIsVisible(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewBool(c, IsWindowVisible(hwnd()) != 0); }
static JSValue jsIsFocused(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewBool(c, GetForegroundWindow() == hwnd()); }
static JSValue jsIsLoading(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewBool(c, hostIsLoading()); }

static std::string processImageOf(HWND h) {
  DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
  if (!pid) return "";
  HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!hp) return "";
  wchar_t buf[1024]; DWORD len = 1024;
  std::string out;
  if (QueryFullProcessImageNameW(hp, 0, buf, &len)) out = wideToUtf8(std::wstring(buf, len));
  CloseHandle(hp);
  return out;
}

static std::string canonLower(const std::string& p) {
  std::string c = canonicalPathW(utf8ToWide(p));
  if (c.empty()) c = p;
  std::wstring w = toLowerW(utf8ToWide(c));
  while (!w.empty() && w.back() == L'\\') w.pop_back();
  return wideToUtf8(w);
}

struct WinEnumCtx {
  std::string wanted;
  HWND best = nullptr, first = nullptr;
  long long bestArea = 0;
};

static BOOL CALLBACK enumWindowsCb(HWND h, LPARAM lp) {
  auto* ctx = (WinEnumCtx*)lp;
  if (!IsWindowVisible(h)) return TRUE;
  if (GetWindow(h, GW_OWNER)) return TRUE;
  wchar_t cls[256]{}; GetClassNameW(h, cls, 255);
  std::wstring c = toLowerW(cls);
  static const std::set<std::wstring> shellClasses = {
    L"progman", L"workerw", L"shell_traywnd", L"shell_sraywnd", L"shell_secondarytraywnd",
    L"thumbnaildevicehelperwnd", L"edgeuiinputtopwndclass", L"dummydwmlistenerwindow",
    L"xamlexplorerhostislandwindow", L"foregroundstaging", L"applicationmanager_desktopshellwindow"
  };
  if (shellClasses.count(c)) return TRUE;
  if (c == L"matetvdesktopwnd") return TRUE;
  std::string exe = processImageOf(h);
  if (exe.empty() || canonLower(exe) != ctx->wanted) return TRUE;
  WINDOWPLACEMENT wp{}; wp.length = sizeof(wp);
  long long area = 0;
  if (GetWindowPlacement(h, &wp)) {
    RECT r = wp.rcNormalPosition;
    area = (long long)std::max(0L, r.right - r.left) * std::max(0L, r.bottom - r.top);
  }
  if (area > 0 && area < 10000) return TRUE;
  if (!ctx->first) ctx->first = h;
  if (GetWindowTextLengthW(h) > 0 && area > ctx->bestArea) { ctx->bestArea = area; ctx->best = h; }
  return TRUE;
}

static JSValue jsActivateRunningWindow(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::string target = argStr(argc, argv, 0);
  if (target.empty() || target.size() < 4 || target.substr(target.size() - 4) != ".exe") return JS_NewBool(c, false);
  WinEnumCtx ctx{canonLower(target), nullptr, nullptr, 0};
  EnumWindows(enumWindowsCb, (LPARAM)&ctx);
  HWND hit = ctx.best ? ctx.best : ctx.first;
  if (!hit) return JS_NewBool(c, false);
  HWND fg0 = GetForegroundWindow();
  DWORD curTid = GetCurrentThreadId();
  DWORD fgTid = fg0 ? GetWindowThreadProcessId(fg0, nullptr) : 0;
  DWORD hitTid = GetWindowThreadProcessId(hit, nullptr);
  auto attach = [](DWORD a, DWORD b) { return (a && b && a != b) ? AttachThreadInput(a, b, TRUE) : FALSE; };
  bool a1 = attach(curTid, fgTid), a2 = attach(curTid, hitTid);
  if (IsIconic(hit)) ShowWindow(hit, SW_RESTORE);
  BringWindowToTop(hit);
  SetForegroundWindow(hit);
  SetFocus(hit);
  if (a1) AttachThreadInput(curTid, fgTid, FALSE);
  if (a2) AttachThreadInput(curTid, hitTid, FALSE);
  if (GetForegroundWindow() != hit) { SwitchToThisWindow(hit, TRUE); SetForegroundWindow(hit); }
  return JS_NewBool(c, GetForegroundWindow() == hit);
}

static JSValue jsShellOpen(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring p = argStrW(argc, argv, 0);
  INT_PTR r = (INT_PTR)ShellExecuteW(hwnd(), L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  return JS_NewBool(c, r > 32);
}

static JSValue jsOpenMusicFolder(JSContext* c, JSValueConst, int, JSValueConst*) {
  ShellExecuteW(hwnd(), L"open", L"explorer.exe", L"shell:My Music", nullptr, SW_SHOWNORMAL);
  return JS_UNDEFINED;
}

// ---------- Autostart (HKCU Run) ----------
static constexpr const wchar_t* RUN_SUBKEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static constexpr const wchar_t* RUN_VALUE = L"mate-tv-desktop";

static std::wstring currentExePathW() {
  wchar_t buf[MAX_PATH]{}; GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return buf;
}

static JSValue jsGetAutostart(JSContext* c, JSValueConst, int, JSValueConst*) {
  HKEY k = nullptr;
  bool ok = false;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_SUBKEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
    wchar_t val[1024]{}; DWORD cb = sizeof(val), type = 0;
    ok = (RegQueryValueExW(k, RUN_VALUE, nullptr, &type, (LPBYTE)val, &cb) == ERROR_SUCCESS);
    RegCloseKey(k);
  }
  return JS_NewBool(c, ok);
}

static JSValue jsSetAutostart(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  bool on = JS_ToBool(c, argv[0]);
  HKEY k = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_SUBKEY, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return JS_NewBool(c, false);
  if (on) {
    std::wstring cmd = L"\"" + currentExePathW() + L"\"";
    RegSetValueExW(k, RUN_VALUE, 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
  } else {
    RegDeleteValueW(k, RUN_VALUE);
  }
  RegCloseKey(k);
  return JS_NewBool(c, true);
}

// ---------- Wallpaper picker dialog ----------
static JSValue jsPickWallpaperDialog(JSContext* c, JSValueConst, int, JSValueConst*) {
  std::string out;
  IFileOpenDialog* dlg = nullptr;
  if (CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)) == S_OK) {
    COMDLG_FILTERSPEC specs[2] = {
      {L"图片/视频", L"*.jpg;*.jpeg;*.png;*.webp;*.gif;*.mp4;*.webm"},
      {L"所有文件", L"*.*"}
    };
    dlg->SetFileTypes(2, specs);
    dlg->SetTitle(L"选择壁纸");
    if (dlg->Show(hwnd()) == S_OK) {
      IShellItem* item = nullptr;
      if (dlg->GetResult(&item) == S_OK) {
        LPWSTR path = nullptr;
        if (item->GetDisplayName(SIGDN_FILESYSPATH, &path) == S_OK) {
          out = wideToUtf8(path);
          CoTaskMemFree(path);
        }
        item->Release();
      }
    }
    dlg->Release();
  }
  return JS_NewStringLen(c, out.c_str(), out.size());
}

// ---------- WinHTTP HTTPS GET (worker thread -> main thread promise resolve) ----------
static JSValue makeHttpResultObj(JSContext* c, int status, double retryAfter, const std::string& body) {
  JSValue o = JS_NewObject(c);
  JS_SetPropertyStr(c, o, "status", JS_NewInt32(c, status));
  JS_SetPropertyStr(c, o, "retryAfter", JS_NewFloat64(c, retryAfter));
  JS_SetPropertyStr(c, o, "body", JS_NewStringLen(c, body.data(), body.size()));
  return o;
}

static JSValue jsHttpGet(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring url = argStrW(argc, argv, 0);
  std::string headers = argStr(argc, argv, 1);
  uint32_t timeoutMs = 8000, maxBytes = 512 * 1024;
  JS_ToUint32(c, &timeoutMs, argv[2]); JS_ToUint32(c, &maxBytes, argv[3]);

  JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
  JSValue promise = JS_NewPromiseCapability(c, resolving);
  JSValue resolveFn = resolving[0];
  JSValue rejectFn = resolving[1];
  JS_FreeValue(c, rejectFn);

  std::thread([url, headers, timeoutMs, maxBytes, resolveFn]() mutable {
    int status = 0;
    double retryAfter = 0;
    std::string body;
    HINTERNET hSession = nullptr, hConn = nullptr, hReq = nullptr;
    do {
      URL_COMPONENTS uc{}; uc.dwStructSize = sizeof(uc);
      wchar_t hostBuf[512]{}; wchar_t pathBuf[8192]{};
      uc.lpszHostName = hostBuf; uc.dwHostNameLength = 511;
      uc.lpszUrlPath = pathBuf; uc.dwUrlPathLength = 8191;
      if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) break;
      hSession = WinHttpOpen(L"MateTV-Desktop/0.2.5", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
      if (!hSession) break;
      WinHttpSetTimeouts(hSession, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
      hConn = WinHttpConnect(hSession, hostBuf, uc.nPort, 0);
      if (!hConn) break;
      wchar_t verb[] = L"GET";
      hReq = WinHttpOpenRequest(hConn, verb, pathBuf, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0);
      if (!hReq) break;
      // Do not auto-follow outside expected security? WinHTTP follows redirects by default; keep default like Node? Node https does not follow redirect.
      DWORD redir = WINHTTP_DISABLE_REDIRECTS;
      WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
      std::wstring hdrW = utf8ToWide(headers);
      LPCWSTR lpHdr = hdrW.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrW.c_str();
      DWORD hdrLen = hdrW.empty() ? 0 : (DWORD)-1L;
      if (!WinHttpSendRequest(hReq, lpHdr, hdrLen, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) break;
      if (!WinHttpReceiveResponse(hReq, nullptr)) break;
      DWORD st = 0, stSize = sizeof(st);
      WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &stSize, WINHTTP_NO_HEADER_INDEX);
      status = (int)st;
      // Retry-After custom header
      wchar_t raBuf[64]{}; DWORD raLen = sizeof(raBuf);
      const wchar_t raName[] = L"Retry-After";
      if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CUSTOM, (LPWSTR)raName, raBuf, &raLen, WINHTTP_NO_HEADER_INDEX)) {
        retryAfter = _wtof(raBuf);
      }
      if (status != 200 && status != 429 && status != 503) break;
      for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
        std::vector<char> chunk(std::min<DWORD>(avail, 65536));
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, chunk.data(), (DWORD)chunk.size(), &rd) || rd == 0) break;
        if (body.size() + rd > maxBytes) { status = 413; body.clear(); break; }
        body.append(chunk.data(), rd);
      }
    } while (0);
    if (hReq) WinHttpCloseHandle(hReq);
    if (hConn) WinHttpCloseHandle(hConn);
    if (hSession) WinHttpCloseHandle(hSession);

    J()->postTask([status, retryAfter, body, resolveFn]() mutable {
      JSValue arg = makeHttpResultObj(C(), status, retryAfter, body);
      JSValue r = JS_Call(C(), resolveFn, JS_UNDEFINED, 1, &arg);
      if (JS_IsException(r)) J()->reportException(r); else JS_FreeValue(C(), r);
      JS_FreeValue(C(), arg);
      JS_FreeValue(C(), resolveFn);
    });
  }).detach();

  return promise;
}

// ---------- Child process (matetv-helper.exe) ----------
struct ProcInfo {
  HANDLE hProcess = nullptr;
  HANDLE hStdin = nullptr;
  std::mutex writeMu;
};
static std::map<int, std::shared_ptr<ProcInfo>> g_procs;
static std::mutex g_procsMu;
static int g_nextProcId = 1;

static void runProcReader(int id, HANDLE hOutRead, std::shared_ptr<ProcInfo> info) {
  char buf[16384];
  for (;;) {
    DWORD rd = 0;
    if (!ReadFile(hOutRead, buf, sizeof(buf), &rd, nullptr) || rd == 0) break;
    std::string chunk(buf, rd);
    J()->postTask([id, chunk]() {
      JSValue global = JS_GetGlobalObject(C());
      JSValue fn = JS_GetPropertyStr(C(), global, "__procData");
      if (JS_IsFunction(C(), fn)) {
        JSValue u8 = J()->toUint8Array((const uint8_t*)chunk.data(), chunk.size());
        JSValue a[2] = {JS_NewInt32(C(), id), u8};
        JSValue r = JS_Call(C(), fn, JS_UNDEFINED, 2, a);
        if (JS_IsException(r)) J()->reportException(r); else JS_FreeValue(C(), r);
        JS_FreeValue(C(), a[0]); JS_FreeValue(C(), a[1]);
      }
      JS_FreeValue(C(), fn); JS_FreeValue(C(), global);
    });
  }
  CloseHandle(hOutRead);
  WaitForSingleObject(info->hProcess, INFINITE);
  J()->postTask([id, info]() {
    {
      std::lock_guard<std::mutex> lk(info->writeMu);
      if (info->hStdin) { CloseHandle(info->hStdin); info->hStdin = nullptr; }
    }
    {
      std::lock_guard<std::mutex> lk(g_procsMu);
      g_procs.erase(id);
    }
    JSValue global = JS_GetGlobalObject(C());
    JSValue fn = JS_GetPropertyStr(C(), global, "__procExit");
    if (JS_IsFunction(C(), fn)) {
      JSValue a[1] = {JS_NewInt32(C(), id)};
      JSValue r = JS_Call(C(), fn, JS_UNDEFINED, 1, a);
      if (JS_IsException(r)) J()->reportException(r); else JS_FreeValue(C(), r);
      JS_FreeValue(C(), a[0]);
    }
    JS_FreeValue(C(), fn); JS_FreeValue(C(), global);
  });
}

static JSValue jsProcSpawn(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  std::wstring exe = argStrW(argc, argv, 0);
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE hInRead = nullptr, hInWrite = nullptr, hOutRead = nullptr, hOutWrite = nullptr;
  if (!CreatePipe(&hInRead, &hInWrite, &sa, 0)) return JS_NewInt32(c, -1);
  if (!CreatePipe(&hOutRead, &hOutWrite, &sa, 0)) {
    CloseHandle(hInRead); CloseHandle(hInWrite); return JS_NewInt32(c, -1);
  }
  SetHandleInformation(hInWrite, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(hOutRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{}; si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = hInRead; si.hStdOutput = hOutWrite; si.hStdError = hOutWrite;
  PROCESS_INFORMATION pi{};
  std::wstring cmdLine = L"\"" + exe + L"\"";
  std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end()); cmdBuf.push_back(0);
  BOOL ok = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(hInRead); CloseHandle(hOutWrite);
  if (!ok) {
    CloseHandle(hInWrite); CloseHandle(hOutRead);
    return JS_NewInt32(c, -1);
  }
  CloseHandle(pi.hThread);
  auto info = std::make_shared<ProcInfo>();
  info->hProcess = pi.hProcess; info->hStdin = hInWrite;
  int id = g_nextProcId++;
  {
    std::lock_guard<std::mutex> lk(g_procsMu);
    g_procs[id] = info;
  }
  std::thread(runProcReader, id, hOutRead, info).detach();
  return JS_NewInt32(c, id);
}

static JSValue jsProcWrite(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  int id = 0; JS_ToInt32(c, &id, argv[0]);
  std::string data = argStr(argc, argv, 1);
  std::shared_ptr<ProcInfo> info;
  {
    std::lock_guard<std::mutex> lk(g_procsMu);
    auto it = g_procs.find(id); if (it == g_procs.end()) return JS_NewBool(c, false);
    info = it->second;
  }
  std::lock_guard<std::mutex> lk(info->writeMu);
  if (!info->hStdin) return JS_NewBool(c, false);
  DWORD wr = 0;
  BOOL ok = WriteFile(info->hStdin, data.data(), (DWORD)data.size(), &wr, nullptr);
  return JS_NewBool(c, ok && wr == data.size());
}

static JSValue jsProcKill(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  int id = 0; JS_ToInt32(c, &id, argv[0]);
  std::shared_ptr<ProcInfo> info;
  {
    std::lock_guard<std::mutex> lk(g_procsMu);
    auto it = g_procs.find(id); if (it == g_procs.end()) return JS_UNDEFINED;
    info = it->second;
  }
  {
    std::lock_guard<std::mutex> lk(info->writeMu);
    if (info->hStdin) { CloseHandle(info->hStdin); info->hStdin = nullptr; }
  }
  TerminateProcess(info->hProcess, 0);
  CloseHandle(info->hProcess);
  info->hProcess = nullptr;
  return JS_UNDEFINED;
}

// ---------- Native init hooks ----------
static JSValue jsPostToWeb(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  hostPostToWeb(argStr(argc, argv, 0));
  return JS_UNDEFINED;
}
static JSValue jsQuitNow(JSContext* c, JSValueConst, int, JSValueConst*) { hostQuitNow(); return JS_UNDEFINED; }
static JSValue jsLog(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  logLine(std::string("[js:") + argStr(argc, argv, 0) + "] " + argStr(argc, argv, 1));
  return JS_UNDEFINED;
}

static void closeAllProcs() {
  std::vector<std::shared_ptr<ProcInfo>> list;
  {
    std::lock_guard<std::mutex> lk(g_procsMu);
    for (auto& kv : g_procs) list.push_back(kv.second);
    g_procs.clear();
  }
  for (auto& info : list) {
    {
      std::lock_guard<std::mutex> lk(info->writeMu);
      if (info->hStdin) { CloseHandle(info->hStdin); info->hStdin = nullptr; }
    }
    if (info->hProcess) TerminateProcess(info->hProcess, 0);
  }
}

void cleanupNativeApi() { closeAllProcs(); }

void installNativeApi(void* p) {
  (void)p;
  JSContext* c = C();
  JSValue global = JS_GetGlobalObject(c);
  JSValue n = JS_NewObject(c);
  auto def = [&](const char* name, JSCFunction* fn, int len) {
    JS_SetPropertyStr(c, n, name, JS_NewCFunction(c, fn, name, len));
  };
  def("fsRead", jsFsRead, 1);
  def("fsReadUtf8", jsFsReadUtf8, 1);
  def("fsWrite", jsFsWrite, 2);
  def("fsExists", jsFsExists, 1);
  def("fsStat", jsFsStat, 1);
  def("fsReaddir", jsFsReaddir, 2);
  def("fsMkdirp", jsFsMkdirp, 1);
  def("fsRename", jsFsRename, 2);
  def("fsRm", jsFsRm, 1);
  def("fsRealpath", jsFsRealpath, 1);
  def("fsReadlink", jsFsReadlink, 1);
  def("fsCopy", jsFsCopy, 2);
  def("getEnv", jsGetEnv, 1);
  def("hostname", jsHostname, 0);
  def("username", jsUsername, 0);
  def("regGetValue", jsRegGetValue, 3);
  def("regEnumSubKeys", jsRegEnumSubKeys, 3);
  def("ansiToUtf8", jsAnsiToUtf8, 1);
  def("expandEnv", jsExpandEnv, 1);
  def("folderPath", jsFolderPath, 1);
  def("pidlToPath", jsPidlToPath, 1);
  def("iconPngFor", jsIconPngFor, 2);
  def("shellIconLocation", jsShellIconLocation, 1);
  def("shellIconPng", jsShellIconPng, 2);
  def("pngEncode", jsPngEncode, 3);
  def("md5Hex", jsMd5Hex, 1);
  def("sendToBottom", jsSendToBottom, 0);
  def("fillScreen", jsFillScreen, 0);
  def("appBarGetState", jsAppBarGetState, 0);
  def("appBarSetState", jsAppBarSetState, 1);
  def("ensureTaskbarVisible", jsEnsureTaskbarVisible, 0);
  def("displayInfo", jsDisplayInfo, 0);
  def("minimizeWindow", jsMinimizeWindow, 0);
  def("restoreWindow", jsRestoreWindow, 0);
  def("restoreWindowNoFocus", jsRestoreWindowNoFocus, 0);
  def("showWindow", jsShowWindow, 0);
  def("focusWindow", jsFocusWindow, 0);
  def("isMinimized", jsIsMinimized, 0);
  def("isVisible", jsIsVisible, 0);
  def("isFocused", jsIsFocused, 0);
  def("isLoading", jsIsLoading, 0);
  def("activateRunningWindow", jsActivateRunningWindow, 1);
  def("shellOpen", jsShellOpen, 1);
  def("openMusicFolder", jsOpenMusicFolder, 0);
  def("getAutostart", jsGetAutostart, 0);
  def("setAutostart", jsSetAutostart, 1);
  def("pickWallpaperDialog", jsPickWallpaperDialog, 0);
  def("httpGet", jsHttpGet, 4);
  def("procSpawn", jsProcSpawn, 1);
  def("procWrite", jsProcWrite, 2);
  def("procKill", jsProcKill, 1);
  def("postToWeb", jsPostToWeb, 1);
  def("quitNow", jsQuitNow, 0);
  def("log", jsLog, 2);

  JS_SetPropertyStr(c, global, "__native", n);
  JS_FreeValue(c, global);
}

} // namespace mt
