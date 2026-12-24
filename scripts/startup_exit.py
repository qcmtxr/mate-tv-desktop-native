#!/usr/bin/env python3
"""冷启动与退出耗时对照：重写版 bin\\MateTV.exe vs 原版 Electron（dist\\win-unpacked）。

口径：
  启动 = CreateProcess → 该进程出现首个可见顶层窗口（重写版额外要求窗口已 SHOW）。
  退出 = 发送退出消息 → 进程结束；超时（>30s）记为 timeout。

用法: python scripts/startup_exit.py [次数，默认 3]
"""
import ctypes
import os
import subprocess
import sys
import time
from ctypes import wintypes

user32 = ctypes.WinDLL("user32", use_last_error=True)
user32.FindWindowW.restype = wintypes.HWND
user32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.HWND]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.EnumWindows.argtypes = [ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM), wintypes.LPARAM]
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.GetWindowTextLengthW.argtypes = [wintypes.HWND]

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CASES = {
    "rewrite": (os.path.join(ROOT, "bin"), os.path.join(ROOT, "bin", "MateTV.exe")),
    "electron": (
        os.path.join(os.path.dirname(ROOT), "mate-tv-desktop", "dist", "win-unpacked"),
        os.path.join(os.path.dirname(ROOT), "mate-tv-desktop", "dist", "win-unpacked", "MateTV Desktop.exe"),
    ),
}

WM_MT_QUIT = 0x8003
WM_CLOSE = 0x0010


def windows_of(pid):
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def cb(hwnd, _):
        p = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(hwnd) and user32.GetWindowTextLengthW(hwnd) > 0:
            found.append(hwnd)
        return True

    user32.EnumWindows(cb, 0)
    return found


def run_case(name, cwd, exe, rounds):
    starts, exits = [], []
    for i in range(rounds):
        t0 = time.time()
        p = subprocess.Popen([exe], cwd=cwd)
        hwnd = None
        if name == "rewrite":
            # 宿主先创建隐藏窗口、首屏就绪后才 ShowWindow：必须等"可见"，否则会误记为几十毫秒
            while time.time() - t0 < 30:
                h = user32.FindWindowW("MateTVDesktopWnd", None)
                if h and user32.IsWindowVisible(h):
                    hwnd = h
                    break
                time.sleep(0.05)
        else:
            while time.time() - t0 < 30:
                ws = windows_of(p.pid)
                if ws:
                    hwnd = ws[0]
                    break
                time.sleep(0.05)
        startup = time.time() - t0
        starts.append(startup)
        # 启动后再等 2s 让首屏渲染完成，再测退出
        time.sleep(2.0)
        t1 = time.time()
        if hwnd:
            user32.PostMessageW(hwnd, WM_MT_QUIT if name == "rewrite" else WM_CLOSE, 0, 0)
        try:
            rc = p.wait(timeout=30)
            exits.append((time.time() - t1, rc))
        except subprocess.TimeoutExpired:
            exits.append((time.time() - t1, "timeout"))
            subprocess.run(["taskkill", "/PID", str(p.pid), "/T", "/F"], capture_output=True)
        time.sleep(1.5)
    s = ", ".join(f"{x:.2f}" for x in starts)
    e = ", ".join(f"{d:.2f}(rc={rc})" for d, rc in exits)
    print(f"{name}: startup [{s}]s  exit [{e}]s")
    return starts, exits


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 3
    for name in ("rewrite", "electron"):
        cwd, exe = CASES[name]
        if not os.path.exists(exe):
            print(f"{name}: SKIP (missing {exe})")
            continue
        run_case(name, cwd, exe, rounds)


if __name__ == "__main__":
    main()