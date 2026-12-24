#include "tray_manager.h"
#include "../common/protocol.h"

#include <shellapi.h>

namespace mt {

TrayManager::~TrayManager() { destroy(); }

bool TrayManager::create(HWND hwnd, const std::wstring& assetsDirW) {
  hwnd_ = hwnd;
  assetsDirW_ = assetsDirW;
  if (!icon_) {
    std::wstring ico = assetsDirW + L"\\assets\\tray.ico";
    // 按系统托盘小图标尺寸加载多尺寸 ICO（原版 Electron nativeImage 自动选帧的等价行为），
    // 高 DPI 下不再把 32px 位图拉大发虚；加载失败回退 32px
    int cx = GetSystemMetrics(SM_CXSMICON), cy = GetSystemMetrics(SM_CYSMICON);
    if (cx <= 0 || cy <= 0) { cx = 16; cy = 16; }
    icon_ = (HICON)LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, cx, cy, LR_LOADFROMFILE);
    if (!icon_) icon_ = (HICON)LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, 32, 32, LR_LOADFROMFILE);
  }
  if (!icon_) {
    logLine("[tray] tray.ico not found");
    return false;
  }
  NOTIFYICONDATAW nid{};
  nid.cbSize = sizeof(nid);
  nid.hWnd = hwnd_;
  nid.uID = 1;
  nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  nid.uCallbackMessage = WM_MT_TRAY;
  nid.hIcon = icon_;
  wcscpy_s(nid.szTip, L"MateTV Desktop");
  added_ = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
  return added_;
}

void TrayManager::recreate() {
  // explorer 重启后托盘需要重新添加；HICON 仍有效，先删旧项再重新注册
  if (!hwnd_) return;
  if (added_) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    added_ = false;
  }
  NOTIFYICONDATAW nid{};
  nid.cbSize = sizeof(nid);
  nid.hWnd = hwnd_;
  nid.uID = 1;
  nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  nid.uCallbackMessage = WM_MT_TRAY;
  nid.hIcon = icon_;
  wcscpy_s(nid.szTip, L"MateTV Desktop");
  added_ = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
  logLine(std::string("[tray] recreated after TaskbarCreated: ") + (added_ ? "ok" : "failed"));
}

void TrayManager::notify(const std::wstring& title, const std::wstring& text) {
  if (!hwnd_ || !added_) return;
  NOTIFYICONDATAW nid{};
  nid.cbSize = sizeof(nid);
  nid.hWnd = hwnd_;
  nid.uID = 1;
  nid.uFlags = NIF_INFO;
  nid.dwInfoFlags = NIIF_WARNING;
  nid.uTimeout = 10000;
  wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
  wcsncpy_s(nid.szInfo, text.c_str(), _TRUNCATE);
  const BOOL ok = Shell_NotifyIconW(NIM_MODIFY, &nid);
  logLine(std::string("[tray] notify: ") + (ok ? "ok" : "failed"));
}

void TrayManager::destroy() {
  if (hwnd_ && added_) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
  }
  added_ = false;
  if (icon_) {
    DestroyIcon(icon_);
    icon_ = nullptr;
  }
  hwnd_ = nullptr;
}

int TrayManager::showPopup(const std::vector<TrayMenuItem>& items) {
  if (!hwnd_) return -1;
  HMENU menu = CreatePopupMenu();
  if (!menu) return -1;
  uint32_t idx = 0;
  for (const auto& item : items) {
    if (item.separator) {
      AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    } else {
      UINT flags = MF_STRING | (item.checked ? MF_CHECKED : 0);
      AppendMenuW(menu, flags, 1000 + (UINT)idx, item.label.c_str());
    }
    idx++;
  }
  SetForegroundWindow(hwnd_);
  POINT pt{};
  GetCursorPos(&pt);
  UINT cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd_, nullptr);
  PostMessageW(hwnd_, WM_NULL, 0, 0);
  DestroyMenu(menu);
  return cmd >= 1000 ? (int)(cmd - 1000) : -1;
}

bool TrayManager::handleCallback(LPARAM lParam) {
  if (!clickHandler_) return false;
  if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU || lParam == WM_LBUTTONDBLCLK) {
    clickHandler_("right");
    return true;
  }
  if (lParam == WM_LBUTTONUP) {
    clickHandler_("left");
    return true;
  }
  return false;
}

} // namespace mt
