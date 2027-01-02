// WindowManager::activateRunningWindow 回归：已运行应用「挂后台」后再次点击图标必须能拉起。
// 覆盖三类匹配：exe 精确命中（原有行为）、启动器桩（lnk 目标 exe 只负责拉起，窗口属于同目录子树里
// 同前缀的另一个 exe，如 WorkBuddy.lnk → WorkBuddy.exe → versions\<ver>\WorkBuddy-app.exe）、
// 以及同一映射下窗口被隐藏到托盘（ShowWindow SW_HIDE）的兜底。
// 夹具：把系统自带的 mstsc.exe 复制成 fx\StubApp.exe（只作路径，不运行）与 fx\versions\1\StubApp-app.exe（真正运行）。
#include "host/window_manager.h"

#include <windows.h>

#include <cstdio>
#include <string>

namespace {

int g_fail = 0;

void check(const char* name, bool ok) {
  std::printf("%s %s\n", ok ? "OK  " : "FAIL", name);
  if (!ok) ++g_fail;
}

std::string toUtf8(const std::wstring& w) {
  if (w.empty()) return "";
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
  return out;
}

std::wstring exeDir() {
  wchar_t buf[1024]{};
  GetModuleFileNameW(nullptr, buf, 1023);
  std::wstring p = buf;
  return p.substr(0, p.find_last_of(L'\\'));
}

struct FindCtx { DWORD pid; HWND hit; };

BOOL CALLBACK findWindowCb(HWND h, LPARAM lp) {
  auto* ctx = (FindCtx*)lp;
  DWORD pid = 0;
  GetWindowThreadProcessId(h, &pid);
  if (pid == ctx->pid && IsWindowVisible(h) && GetWindowTextLengthW(h) > 0) { ctx->hit = h; return FALSE; }
  return TRUE;
}

}  // namespace

int main() {
  const std::wstring base = exeDir() + L"\\fx";
  const std::wstring verDir = base + L"\\versions\\1";
  const std::wstring stubExe = base + L"\\StubApp.exe";
  const std::wstring appExe = verDir + L"\\StubApp-app.exe";
  CreateDirectoryW(base.c_str(), nullptr);
  CreateDirectoryW((base + L"\\versions").c_str(), nullptr);
  CreateDirectoryW(verDir.c_str(), nullptr);
  wchar_t sys[MAX_PATH]{};
  GetSystemDirectoryW(sys, MAX_PATH);
  const std::wstring src = std::wstring(sys) + L"\\mstsc.exe";
  if (!CopyFileW(src.c_str(), stubExe.c_str(), FALSE) || !CopyFileW(src.c_str(), appExe.c_str(), FALSE)) {
    std::printf("FAIL setup-copy cannot copy mstsc.exe\n");
    return 1;
  }

  mt::WindowManager wm;
  // 负例：不存在的应用不能被误判成已激活（否则调用方不会再走 shellOpen 真正启动）
  check("activate.nonexistent-returns-false",
        !wm.activateRunningWindow(toUtf8(base + L"\\NoSuch\\NoSuch-app.exe")));

  // 启动夹具窗口进程（mstsc 对话框，标题为 exe 路径、面积 > 10000，符合主窗口候选）
  std::wstring cmdLine = L"\"" + appExe + L"\"";
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(appExe.c_str(), cmdLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    std::printf("FAIL setup-launch cannot start fixture\n");
    return 1;
  }
  HWND h = nullptr;
  for (int i = 0; i < 60 && !h; ++i) {  // 最多等 6s：对话框显示需要 1~2s
    FindCtx ctx{pi.dwProcessId, nullptr};
    EnumWindows(findWindowCb, (LPARAM)&ctx);
    h = ctx.hit;
    if (!h) Sleep(100);
  }
  if (!h) { std::printf("FAIL setup-window fixture window not found\n"); TerminateProcess(pi.hProcess, 0); return 1; }

  // 1) 精确匹配：最小化 → 还原并到前台（原行为不回归）
  ShowWindow(h, SW_MINIMIZE);
  Sleep(300);
  bool okExact = wm.activateRunningWindow(toUtf8(appExe));
  check("activate.exact-minimized", okExact && !IsIconic(h) && GetForegroundWindow() == h);

  // 2) 启动器桩 + 最小化：按 lnk 目标 exe（StubApp.exe，不是承载窗口的 exe）拉起
  ShowWindow(h, SW_MINIMIZE);
  Sleep(300);
  bool okStub = wm.activateRunningWindow(toUtf8(stubExe));
  check("activate.stub-exe-minimized", okStub && !IsIconic(h) && GetForegroundWindow() == h);

  // 3) 启动器桩 + 隐藏到托盘（SW_HIDE，IsWindowVisible=false）
  ShowWindow(h, SW_HIDE);
  Sleep(300);
  bool okTray = wm.activateRunningWindow(toUtf8(stubExe));
  check("activate.stub-exe-hidden", okTray && IsWindowVisible(h) && GetForegroundWindow() == h);

  // 4) 精确 exe + 隐藏到托盘：目标 exe 本身就是承载窗口的 exe（如微信关到托盘）
  ShowWindow(h, SW_HIDE);
  Sleep(300);
  bool okExactTray = wm.activateRunningWindow(toUtf8(appExe));
  check("activate.exact-hidden", okExactTray && IsWindowVisible(h) && GetForegroundWindow() == h);

  // 5) 负向：目标未运行时，同目录同前缀连写（Browser）或更新器（-update）窗口不得误判为已激活
  TerminateProcess(pi.hProcess, 0);
  WaitForSingleObject(pi.hProcess, 2000);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  Sleep(200);
  const std::wstring sibNames[2] = {L"StubAppBrowser.exe", L"StubApp-update.exe"};
  std::wstring sibPaths[2];
  PROCESS_INFORMATION sibPi[2]{};
  for (int i = 0; i < 2; ++i) {
    sibPaths[i] = base + L"\\" + sibNames[i];
    CopyFileW(src.c_str(), sibPaths[i].c_str(), FALSE);
    std::wstring sc = L"\"" + sibPaths[i] + L"\"";
    STARTUPINFOW ssi{sizeof(ssi)};
    CreateProcessW(sibPaths[i].c_str(), sc.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &ssi, &sibPi[i]);
    for (int k = 0; k < 50; ++k) {
      FindCtx fctx{sibPi[i].dwProcessId, nullptr};
      EnumWindows(findWindowCb, (LPARAM)&fctx);
      if (fctx.hit) break;
      Sleep(100);
    }
  }
  check("activate.unrelated-prefix-windows-ignored", !wm.activateRunningWindow(toUtf8(stubExe)));
  for (int i = 0; i < 2; ++i) {
    TerminateProcess(sibPi[i].hProcess, 0);
    WaitForSingleObject(sibPi[i].hProcess, 2000);
    CloseHandle(sibPi[i].hThread);
    CloseHandle(sibPi[i].hProcess);
    DeleteFileW(sibPaths[i].c_str());
  }
  Sleep(200);

  // 收尾：清理临时目录（夹具进程均已结束）
  Sleep(200);
  DeleteFileW(appExe.c_str());
  DeleteFileW(stubExe.c_str());
  RemoveDirectoryW(verDir.c_str());
  RemoveDirectoryW((base + L"\\versions").c_str());
  RemoveDirectoryW(base.c_str());
  std::printf("SUMMARY window_activate_failures=%d\n", g_fail);
  return g_fail == 0 ? 0 : 1;
}
