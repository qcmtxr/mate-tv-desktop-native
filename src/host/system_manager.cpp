#include "system_manager.h"
#include "../common/fs_util.h"
#include "../common/png_util.h"

#include <shlobj.h>
#include <shellapi.h>
#include <commdlg.h>
#include <shlwapi.h>
#include <bcrypt.h>
#include <winhttp.h>
#include <algorithm>
#include <thread>

namespace mt {

namespace {

constexpr const wchar_t* kRunSubKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValue = L"mate-tv-desktop";

std::wstring currentExePathW() {
  wchar_t buf[MAX_PATH]{};
  GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return buf;
}

uint64_t fileTimeToMs(const FILETIME& ft) {
  ULARGE_INTEGER u{ft.dwLowDateTime, ft.dwHighDateTime};
  return (u.QuadPart >= 116444736000000000ULL) ? (u.QuadPart - 116444736000000000ULL) / 10000ULL : 0;
}

bool removeTreeW(const std::wstring& path, int depth) {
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
      removeTreeW(path + L"\\" + name, depth + 1);
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
  }
  SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
  return RemoveDirectoryW(path.c_str()) != 0;
}

std::string canonicalPathW(const std::wstring& p) {
  HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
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

HICON extractIconSized(const std::wstring& file, int index, int size) {
  HICON h = nullptr;
  UINT id = 0;
  UINT cnt = PrivateExtractIconsW(file.c_str(), index, size, size, &h, &id, 1, 0);
  if (cnt > 0) return h;
  if (h) DestroyIcon(h);
  return nullptr;
}

// HICON → RGBA → PNG（接管 HICON 所有权）
std::vector<uint8_t> hiconToPngBytes(HICON hicon) {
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
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  GetDIBits(hdc, hbm, 0, 0, nullptr, &bmi, DIB_RGB_COLORS);
  int w = bmi.bmiHeader.biWidth, h = std::abs(bmi.bmiHeader.biHeight);
  if (w > 0 && h > 0 && (int64_t)w * h <= 4096LL * 4096) {
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    std::vector<uint8_t> pix((size_t)w * h * 4);
    if (GetDIBits(hdc, hbm, 0, (UINT)h, pix.data(), &bmi, DIB_RGB_COLORS) == (int)(UINT)h) {
      bool anyAlpha = false;
      for (size_t i = 0; i < pix.size(); i += 4) {
        std::swap(pix[i], pix[i + 2]);  // BGRA → RGBA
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

// HBITMAP（IShellItemImageFactory 返回的 32bpp 预乘 alpha 位图）→ RGBA PNG；接管并释放 hbm。
std::vector<uint8_t> hbitmapToPngBytes(HBITMAP hbm) {
  std::vector<uint8_t> out;
  if (!hbm) return out;
  BITMAP bm{};
  if (!GetObjectW(hbm, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0) { DeleteObject(hbm); return out; }
  int w = bm.bmWidth, h = std::abs(bm.bmHeight);
  HDC hdc = GetDC(nullptr);
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  std::vector<uint8_t> pix((size_t)w * h * 4);
  if (GetDIBits(hdc, hbm, 0, (UINT)h, pix.data(), &bmi, DIB_RGB_COLORS) == h) {
    for (size_t i = 0; i < pix.size(); i += 4) {
      std::swap(pix[i], pix[i + 2]);  // BGRA -> RGBA
      uint32_t a = pix[i + 3];
      if (a == 0) { pix[i] = pix[i + 1] = pix[i + 2] = 0; }
      else if (a < 255) {  // 解除预乘 alpha，避免边缘发黑
        for (int c = 0; c < 3; ++c) {
          uint32_t v = (pix[i + c] * 255u + a / 2) / a;
          pix[i + c] = (uint8_t)(v > 255 ? 255 : v);
        }
      }
    }
    out = encodePngRgba(w, h, pix.data());
  }
  ReleaseDC(nullptr, hdc);
  DeleteObject(hbm);
  return out;
}

} // namespace

// ============================ 文件系统 ============================

bool SystemManager::fsExists(const std::wstring& path) const {
  return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool SystemManager::fsRead(const std::wstring& path, std::vector<uint8_t>& out) {
  return readFileBytes(path, out);
}

bool SystemManager::fsReadUtf8(const std::wstring& path, std::string& out) {
  // 先查大小再读文件：原实现先把整个文件读进内存再判 >64MB，超大文件会先撑爆内存
  WIN32_FILE_ATTRIBUTE_DATA fad{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) { out.clear(); return false; }
  uint64_t sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
  if (sz > (64ull << 20)) { out.clear(); return false; }
  std::vector<uint8_t> bytes;
  if (!readFileBytes(path, bytes)) { out.clear(); return false; }
  out.assign((const char*)bytes.data(), bytes.size());
  return true;
}

bool SystemManager::fsWrite(const std::wstring& path, const uint8_t* data, size_t len) {
  std::wstring dir = path;
  bool hasDir = false;
  for (size_t i = dir.size(); i > 0; i--) {
    if (dir[i - 1] == L'\\' || dir[i - 1] == L'/') { dir.resize(i - 1); hasDir = true; break; }
  }
  // 无分隔符的裸文件名（如 "config.json"）不能把整个文件名当目录创建，
  // 否则 SHCreateDirectoryExW 会建出一个同名文件夹，随后写文件必然失败。
  if (hasDir && !dir.empty() && dir.rfind(L"\\\\?\\", 0) != 0) {
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
  }
  return writeFileBytes(path, data, len);
}

bool SystemManager::fsStat(const std::wstring& path, FileStat& out) const {
  DWORD attr = GetFileAttributesW(path.c_str());
  if (attr == INVALID_FILE_ATTRIBUTES) return false;
  out = FileStat{};
  out.isDir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
  out.isFile = !out.isDir;
  out.attr = attr;
  HANDLE h = CreateFileW(fsLongPath(path).c_str(), FILE_READ_ATTRIBUTES,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h != INVALID_HANDLE_VALUE) {
    BY_HANDLE_FILE_INFORMATION bi{};
    if (GetFileInformationByHandle(h, &bi)) {
      out.mtimeMs = fileTimeToMs(bi.ftLastWriteTime);
      out.size = ((uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
    }
    CloseHandle(h);
  }
  return true;
}

std::vector<DirEntry> SystemManager::fsReaddir(const std::wstring& path) {
  std::vector<DirEntry> out;
  WIN32_FIND_DATAW fd{};
  HANDLE hf = FindFirstFileW((normalizeSlashes(path) + L"\\*").c_str(), &fd);
  if (hf == INVALID_HANDLE_VALUE) return out;
  do {
    std::wstring name = fd.cFileName;
    if (name == L"." || name == L"..") continue;
    DirEntry e;
    e.name = wideToUtf8(name);
    e.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    e.isFile = !e.isDir;
    out.push_back(std::move(e));
  } while (FindNextFileW(hf, &fd));
  FindClose(hf);
  return out;
}

bool SystemManager::fsMkdirp(const std::wstring& path) {
  std::wstring p = normalizeSlashes(path);
  while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
  if (!p.empty()) SHCreateDirectoryExW(nullptr, p.c_str(), nullptr);
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool SystemManager::fsRename(const std::wstring& from, const std::wstring& to) {
  return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

bool SystemManager::fsRemove(const std::wstring& path) {
  return removeTreeW(normalizeSlashes(path), 0);
}

bool SystemManager::fsCopy(const std::wstring& from, const std::wstring& to) {
  return CopyFileW(from.c_str(), to.c_str(), FALSE) != 0;
}

bool SystemManager::fsRealpath(const std::wstring& path, std::string& out) {
  std::string r = canonicalPathW(path);
  if (r.empty()) { out.clear(); return false; }
  out = r;
  return true;
}

bool SystemManager::fsReadlink(const std::wstring& path, std::string& out) {
  DWORD attr = GetFileAttributesW(path.c_str());
  if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) { out.clear(); return false; }
  std::string r = canonicalPathW(path);
  if (r.empty()) { out.clear(); return false; }
  out = r;
  return true;
}

// ============================ 环境与设备 ============================

std::string SystemManager::getEnvVar(const std::string& name) const {
  // name 与返回值都是 UTF-8：envStr 内部走 GetEnvironmentVariableW + wideToUtf8，
  // 避免把 ANSI 字节（GetEnvironmentVariableA 的返回）当作 UTF-8 交给 JS。
  return envStr(name.c_str());
}

std::string SystemManager::hostname() const {
  wchar_t b[256]{};
  DWORD n = 256;
  if (!GetComputerNameW(b, &n)) return "";
  return wideToUtf8(std::wstring(b, n));
}

std::string SystemManager::username() const {
  wchar_t b[256]{};
  DWORD n = 256;
  if (!GetUserNameW(b, &n)) return "";
  if (n > 0) n--; // GetUserNameW 返回的 n 含结尾 null
  return wideToUtf8(std::wstring(b, n));
}

// ============================ 注册表 ============================

bool SystemManager::regGetValue(int64_t root, const std::wstring& sub, const std::wstring& value, std::string& out) {
  HKEY hroot = (HKEY)(uintptr_t)(uint64_t)root;
  wchar_t buf[1042];
  DWORD cb = sizeof(buf);
  DWORD type = 0;
  LONG r = RegGetValueW(hroot, sub.empty() ? nullptr : sub.c_str(), value.empty() ? nullptr : value.c_str(),
                        RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, &type, buf, &cb);
  if (r != ERROR_SUCCESS) { out.clear(); return false; }
  std::wstring s(buf);
  while (!s.empty() && s.back() == L'\0') s.pop_back();
  out = wideToUtf8(s);
  return true;
}

std::vector<std::string> SystemManager::regEnumSubKeys(int64_t root, const std::wstring& sub, int maxCount) {
  std::vector<std::string> out;
  HKEY hroot = (HKEY)(uintptr_t)(uint64_t)root;
  HKEY h = nullptr;
  if (RegOpenKeyExW(hroot, sub.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
    if (RegOpenKeyExW(hroot, sub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return out;
  }
  if (maxCount <= 0) maxCount = 600;
  for (int i = 0; i < maxCount; i++) {
    wchar_t name[256];
    DWORD len = 255;
    if (RegEnumKeyExW(h, (DWORD)i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
    out.push_back(wideToUtf8(std::wstring(name, len)));
  }
  RegCloseKey(h);
  return out;
}

// ============================ Shell 辅助 ============================

std::string SystemManager::ansiToUtf8(const std::vector<uint8_t>& bytes) {
  if (bytes.empty()) return "";
  int n = MultiByteToWideChar(CP_ACP, 0, (const char*)bytes.data(), (int)bytes.size(), nullptr, 0);
  std::wstring w(n > 0 ? n : 0, L'\0');
  if (n > 0) MultiByteToWideChar(CP_ACP, 0, (const char*)bytes.data(), (int)bytes.size(), w.data(), n);
  while (!w.empty() && w.back() == L'\0') w.pop_back();
  return wideToUtf8(w);
}

std::wstring SystemManager::expandEnv(const std::wstring& in) {
  wchar_t out[2048];
  DWORD n = ExpandEnvironmentStringsW(in.c_str(), out, 2048);
  return (n > 0 && n < 2048) ? std::wstring(out) : in;
}

bool SystemManager::folderPath(int csidl, std::wstring& out) {
  wchar_t buf[MAX_PATH]{};
  if (SHGetFolderPathW(nullptr, csidl, nullptr, 0, buf) != S_OK) { out.clear(); return false; }
  out = buf;
  return true;
}

bool SystemManager::pidlToPath(const std::vector<uint8_t>& pidl, std::wstring& out) {
  if (pidl.size() < 3) { out.clear(); return false; }
  wchar_t buf[MAX_PATH]{};
  if (!SHGetPathFromIDListW((LPCITEMIDLIST)pidl.data(), buf)) { out.clear(); return false; }
  out = buf;
  return true;
}

// ============================ 图标与图像 ============================

bool SystemManager::iconPngFor(const std::wstring& file, int index, std::vector<uint8_t>& out) {
  out.clear();
  // 192 起步：舞台 1.25 倍缩放下 Dock 图标占 77.5 物理像素，192 提供 2.5× 超采样；
  // 上游 ICO 没有 192 时 PrivateExtractIconsW 会从 256 缩小或退回 96/48/32。
  for (int size : {192, 96, 48, 32}) {
    HICON h = extractIconSized(file, index, size);
    if (!h) continue;
    std::vector<uint8_t> png = hiconToPngBytes(h);  // 接管并释放 HICON
    if (!png.empty()) { out = std::move(png); return true; }
  }
  return false;
}

bool SystemManager::shellIconLocation(const std::wstring& path, std::wstring& outPath, int& outIndex) {
  SHFILEINFOW sfi{};
  if (!SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICONLOCATION)) { outPath.clear(); return false; }
  std::wstring loc = sfi.szDisplayName;
  if (loc.empty()) { outPath.clear(); return false; }
  outPath = loc;
  outIndex = sfi.iIcon;
  return true;
}

bool SystemManager::shellIconPng(const std::wstring& path, bool small, std::vector<uint8_t>& out) {
  // ⑤⑥ shell 兜底此前用 SHGFI_ICON(32px)/SHGFI_SMALLICON(16px)，192 版缓存里照样糊。
  // 改用 IShellItemImageFactory 按 192x192 请求无箭头图标，与 iconPngFor 尺寸对齐。
  out.clear();
  IShellItem* item = nullptr;
  if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item) return false;
  IShellItemImageFactory* fac = nullptr;
  HRESULT hr = item->QueryInterface(IID_PPV_ARGS(&fac));
  item->Release();
  if (FAILED(hr) || !fac) return false;
  SIZE sz{192, 192};
  HBITMAP hbm = nullptr;
  hr = fac->GetImage(sz, SIIGBF_ICONONLY, &hbm);
  fac->Release();
  if (FAILED(hr) || !hbm) { if (hbm) DeleteObject(hbm); return false; }
  out = hbitmapToPngBytes(hbm);
  return !out.empty();
}

bool SystemManager::pngEncode(int w, int h, const std::vector<uint8_t>& rgba, std::vector<uint8_t>& out) {
  out.clear();
  if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
  if (rgba.size() < (size_t)w * h * 4) return false;
  out = encodePngRgba(w, h, rgba.data());
  return true;
}

// ============================ 摘要 ============================

std::string SystemManager::md5Hex(const std::string& in) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE h = nullptr;
  unsigned char hash[16];
  std::string out;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_MD5_ALGORITHM, nullptr, 0) == 0) {
    if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
      if (BCryptHashData(h, (PUCHAR)in.data(), (ULONG)in.size(), 0) == 0 &&
          BCryptFinishHash(h, hash, 16, 0) == 0) {
        const char* hex = "0123456789abcdef";
        out.reserve(32);
        for (int i = 0; i < 16; i++) { out.push_back(hex[hash[i] >> 4]); out.push_back(hex[hash[i] & 15]); }
      }
      BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
  }
  return out;
}

// ============================ 任务栏 AppBar ============================

uint32_t SystemManager::appBarGetState() {
  APPBARDATA abd{};
  abd.cbSize = sizeof(APPBARDATA);
  uintptr_t r = SHAppBarMessage(ABM_GETSTATE, &abd);
  return (uint32_t)(r & 0xffffffffu);
}

void SystemManager::appBarSetState(uint32_t state) {
  APPBARDATA abd{};
  abd.cbSize = sizeof(APPBARDATA);
  abd.lParam = (LONG)state;
  SHAppBarMessage(ABM_SETSTATE, &abd);
}

void SystemManager::ensureTaskbarVisible() {
  for (const wchar_t* cls : {L"Shell_TrayWnd", L"Shell_SrayWnd"}) {
    HWND h = FindWindowW(cls, nullptr);
    if (h && !IsWindowVisible(h)) ShowWindow(h, SW_SHOW);
  }
}

// ============================ Shell 动作 ============================

bool SystemManager::shellOpen(const std::wstring& target) {
  INT_PTR r = (INT_PTR)ShellExecuteW(owner_, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  return r > 32;
}

void SystemManager::openMusicFolder() {
  ShellExecuteW(owner_, L"open", L"explorer.exe", L"shell:My Music", nullptr, SW_SHOWNORMAL);
}

bool SystemManager::getAutostart() {
  HKEY k = nullptr;
  bool ok = false;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunSubKey, 0, KEY_READ, &k) == ERROR_SUCCESS) {
    wchar_t val[1024]{};
    DWORD cb = sizeof(val), type = 0;
    ok = (RegQueryValueExW(k, kRunValue, nullptr, &type, (LPBYTE)val, &cb) == ERROR_SUCCESS);
    RegCloseKey(k);
  }
  return ok;
}

bool SystemManager::setAutostart(bool enable) {
  HKEY k = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunSubKey, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
  bool ok = true;
  if (enable) {
    std::wstring cmd = L"\"" + currentExePathW() + L"\"";
    ok = RegSetValueExW(k, kRunValue, 0, REG_SZ, (const BYTE*)cmd.c_str(),
                        (DWORD)((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
  } else {
    ok = RegDeleteValueW(k, kRunValue) == ERROR_SUCCESS;
  }
  RegCloseKey(k);
  return ok;
}

std::wstring SystemManager::pickWallpaperDialog() {
  std::wstring out;
  IFileOpenDialog* dlg = nullptr;
  if (CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)) == S_OK) {
    COMDLG_FILTERSPEC specs[2] = {
      {L"图片/视频", L"*.jpg;*.jpeg;*.png;*.webp;*.gif;*.mp4;*.webm"},
      {L"所有文件", L"*.*"}
    };
    dlg->SetFileTypes(2, specs);
    dlg->SetTitle(L"选择壁纸");
    if (dlg->Show(owner_) == S_OK) {
      IShellItem* item = nullptr;
      if (dlg->GetResult(&item) == S_OK) {
        LPWSTR path = nullptr;
        if (item->GetDisplayName(SIGDN_FILESYSPATH, &path) == S_OK) {
          out = path;
          CoTaskMemFree(path);
        }
        item->Release();
      }
    }
    dlg->Release();
  }
  return out;
}

// ============================ 网络 ============================

void SystemManager::httpGet(const std::wstring& url, const std::string& headers, uint32_t timeoutMs,
                            size_t maxBytes, const std::wstring& proxy, HttpCallback cb) {
  auto done = std::make_shared<std::atomic<bool>>(false);
  std::thread worker([url, headers, timeoutMs, maxBytes, proxy, cb, done]() mutable {
    HttpReply reply;
    HINTERNET hSession = nullptr, hConn = nullptr, hReq = nullptr;
    do {
      URL_COMPONENTS uc{};
      uc.dwStructSize = sizeof(uc);
      wchar_t hostBuf[512]{};
      wchar_t pathBuf[8192]{};
      uc.lpszHostName = hostBuf;
      uc.dwHostNameLength = 511;
      uc.lpszUrlPath = pathBuf;
      uc.dwUrlPathLength = 8191;
      if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) break;
      // User-Agent 优先取调用方 headers 里的值（版本号由 main_host.js 的 APP_VERSION 单点维护），
      // 避免 C++ 手抄版本号导致升级后天气请求 UA 与歌词/更新 UA 不一致。
      std::wstring ua = L"MateTV-Desktop";
      std::wstring hdrAll = utf8ToWide(headers);
      size_t hp = 0;
      while (hp < hdrAll.size()) {
        size_t nl = hdrAll.find(L'\n', hp);
        if (nl == std::wstring::npos) nl = hdrAll.size();
        std::wstring line = hdrAll.substr(hp, nl - hp);
        size_t colon = line.find(L':');
        if (colon != std::wstring::npos) {
          std::wstring name = line.substr(0, colon);
          for (auto& ch : name) ch = (wchar_t)towlower(ch);
          if (name == L"user-agent") {
            size_t vs = line.find_first_not_of(L" \t", colon + 1);
            size_t ve = line.find_last_not_of(L" \t\r");
            if (vs != std::wstring::npos && ve != std::wstring::npos && ve >= vs) {
              std::wstring val = line.substr(vs, ve - vs + 1);
              if (!val.empty() && val.size() < 200) ua = val;
            }
          }
        }
        hp = nl + 1;
      }
      // 显式网络策略：绝不以 WINHTTP_ACCESS_TYPE_DEFAULT_PROXY 读取系统代理。
      // 直连用 NO_PROXY；仅当调用方显式传入代理地址时才走 NAMED_PROXY。
      if (proxy.empty()) {
        hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0);
      } else {
        hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_NAMED_PROXY, proxy.c_str(),
                               WINHTTP_NO_PROXY_BYPASS, 0);
      }
      if (!hSession) break;
      WinHttpSetTimeouts(hSession, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
      hConn = WinHttpConnect(hSession, hostBuf, uc.nPort, 0);
      if (!hConn) break;
      wchar_t verb[] = L"GET";
      hReq = WinHttpOpenRequest(hConn, verb, pathBuf, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0);
      if (!hReq) break;
      // 显式跟随重定向（WinHTTP 默认最多 10 跳）：更新检查依赖 releases/latest 的 302 跳到具体 tag。
      // 注意 WINHTTP_DISABLE_REDIRECTS 是"禁用特性"标志位（值 1），在此选项下等价于 ALWAYS，
      // 写它会让人误以为不跟随重定向。
      DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
      WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
      std::wstring hdrW = utf8ToWide(headers);
      LPCWSTR lpHdr = hdrW.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrW.c_str();
      DWORD hdrLen = hdrW.empty() ? 0 : (DWORD)-1L;
      if (!WinHttpSendRequest(hReq, lpHdr, hdrLen, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) break;
      if (!WinHttpReceiveResponse(hReq, nullptr)) break;
      DWORD st = 0, stSize = sizeof(st);
      WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &st, &stSize, WINHTTP_NO_HEADER_INDEX);
      reply.status = (int)st;
      wchar_t raBuf[64]{};
      DWORD raLen = sizeof(raBuf);
      const wchar_t raName[] = L"Retry-After";
      if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CUSTOM, (LPWSTR)raName, raBuf, &raLen, WINHTTP_NO_HEADER_INDEX)) {
        reply.retryAfter = _wtof(raBuf);
      }
      if (reply.status != 200 && reply.status != 429 && reply.status != 503) break;
      for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
        std::vector<char> chunk(std::min<DWORD>(avail, 65536));
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, chunk.data(), (DWORD)chunk.size(), &rd) || rd == 0) break;
        if (reply.body.size() + rd > maxBytes) { reply.status = 413; reply.body.clear(); break; }
        reply.body.append(chunk.data(), rd);
      }
    } while (0);
    if (hReq) WinHttpCloseHandle(hReq);
    if (hConn) WinHttpCloseHandle(hConn);
    if (hSession) WinHttpCloseHandle(hSession);
    if (cb) cb(std::move(reply));
    done->store(true);
  });
  {
    // 线程登记在册：先回收已完成的，再把新工作线程入册（不再裸 detach）
    std::lock_guard<std::mutex> lk(httpMu_);
    for (auto it = httpWorkers_.begin(); it != httpWorkers_.end();) {
      if (it->second->load()) {
        if (it->first.joinable()) it->first.join();
        it = httpWorkers_.erase(it);
      } else {
        ++it;
      }
    }
    httpWorkers_.emplace_back(std::move(worker), done);
  }
}

void SystemManager::shutdownHttp() {
  std::lock_guard<std::mutex> lk(httpMu_);
  if (httpWorkers_.empty()) return;
  // 有界等待在途请求（WinHTTP 自身有超时上限，正常几秒内完成）；
  // 超时未完成的放弃等待——进程即将退出，随进程终止（与原 Node 版行为一致）
  uint64_t deadline = nowMs() + 2000;
  for (;;) {
    bool allDone = true;
    for (auto& kv : httpWorkers_) {
      if (!kv.second->load()) { allDone = false; break; }
    }
    if (allDone || nowMs() > deadline) break;
    Sleep(50);
  }
  for (auto& kv : httpWorkers_) {
    if (!kv.first.joinable()) continue;
    if (kv.second->load()) kv.first.join();
    else kv.first.detach();
  }
  httpWorkers_.clear();
  logLine("[http] shutdown: workers released");
}

} // namespace mt
