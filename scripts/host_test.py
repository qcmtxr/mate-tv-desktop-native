#!/usr/bin/env python3
"""Host 层单元测试驱动：编译并运行 NativeHelper 崩溃重启路径测试。

复用 build/obj/host/native_helper.o（产品同一份实现）与 scripts/host_test/helper_stub.cpp。
"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
OUT = os.path.join(BUILD, "host_test")
OBJ = os.path.join(BUILD, "obj", "host", "native_helper.o")
OBJ_SYS = os.path.join(BUILD, "obj", "host", "system_manager.o")
OBJ_WIN = os.path.join(BUILD, "obj", "host", "window_manager.o")


def gxx():
    for c in (os.path.join(os.path.dirname(ROOT), ".toolchain", "mingw64", "bin", "g++.exe"),
              r"D:\mingw64\bin\g++.exe"):
        if os.path.exists(c):
            return c
    sys.exit("g++ not found")


def redirect_server():
    """本地 302 服务：/latest -> 302 -> /tag/v1 -> 200（4 KB 正文）。
    让 http.redirectFollow 用例不依赖 github.com 可达（2026-01-01 实测该站 TCP 建连超时，用例必红）。"""
    import threading
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/latest":
                self.send_response(302)
                self.send_header("Location", "http://127.0.0.1:%d/tag/v1" % self.server.server_address[1])
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            body = b"<html><body>" + b"x" * 4096 + b"</body></html>"
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def main():
    if not os.path.exists(OBJ) or not os.path.exists(OBJ_SYS):
        sys.exit("缺少 build/obj/host/*.o，先跑 python scripts/build.py")
    os.makedirs(OUT, exist_ok=True)
    app_root = os.path.join(OUT, "app")
    scripts = os.path.join(app_root, "scripts")
    os.makedirs(scripts, exist_ok=True)
    common = ["-std=c++20", "-O2", "-DUNICODE", "-D_UNICODE", "-D_CRT_SECURE_NO_WARNINGS",
              "-I", os.path.join(ROOT, "src")]
    stub = os.path.join(scripts, "matetv-helper.exe")
    test = os.path.join(OUT, "helper_restart_test.exe")
    http_test = os.path.join(OUT, "http_test.exe")
    recovery_test = os.path.join(OUT, "recovery_test.exe")
    win_activate_test = os.path.join(OUT, "window_activate_test.exe")
    steps = [
        [gxx(), *common, os.path.join(ROOT, "scripts", "host_test", "helper_stub.cpp"), "-o", stub, "-static"],
        [gxx(), *common, os.path.join(ROOT, "scripts", "host_test", "helper_restart_test.cpp"), OBJ,
         "-o", test, "-static", "-lpthread"],
        [gxx(), *common, os.path.join(ROOT, "scripts", "host_test", "http_test.cpp"), OBJ_SYS,
         "-o", http_test, "-static", "-lwinhttp", "-lurlmon", "-lole32", "-luuid", "-lshell32", "-lgdi32",
         "-lgdiplus", "-lshlwapi", "-lbcrypt", "-lpthread"],
        # 故障恢复策略是纯头文件逻辑，不需要链接产品目标文件
        [gxx(), *common, os.path.join(ROOT, "scripts", "host_test", "recovery_test.cpp"),
         "-o", recovery_test, "-static"],
        # 窗口激活回归（挂后台的已运行应用再次点击图标）：直连产品窗口管理实现 window_manager.o
        [gxx(), *common, os.path.join(ROOT, "scripts", "host_test", "window_activate_test.cpp"), OBJ_WIN,
         "-o", win_activate_test, "-static", "-luser32", "-ldwmapi", "-lshell32", "-lgdi32", "-ladvapi32"],
    ]
    for cmd in steps:
        r = subprocess.run(cmd, cwd=ROOT)
        if r.returncode != 0:
            sys.exit("compile failed")
    rp = subprocess.run([recovery_test], capture_output=True, text=True, encoding="utf-8",
                        errors="replace", timeout=60)
    print(rp.stdout or "", end="")
    if rp.stderr:
        print(rp.stderr, file=sys.stderr)
    if rp.returncode != 0:
        return rp.returncode
    p = subprocess.run([test, app_root], capture_output=True, text=True, encoding="utf-8",
                       errors="replace", timeout=120)
    print(p.stdout or "", end="")
    if p.stderr:
        print(p.stderr, file=sys.stderr)
    if p.returncode != 0:
        return p.returncode
    # 网络契约测试（真实 WinHTTP，需联网；失败会带具体状态码）。重定向用例指向本地 302 服务
    srv = redirect_server()
    try:
        env = dict(os.environ, MATE_HTTP_TEST_REDIRECT_URL="http://127.0.0.1:%d/latest" % srv.server_address[1])
        q = subprocess.run([http_test], capture_output=True, text=True, encoding="utf-8", errors="replace",
                           timeout=180, env=env)
    finally:
        srv.shutdown()
    print(q.stdout or "", end="")
    if q.stderr:
        print(q.stderr, file=sys.stderr)
    if q.returncode != 0:
        return q.returncode
    # 窗口激活回归（真实拉起 winver 夹具窗口，需交互桌面）
    w = subprocess.run([win_activate_test], capture_output=True, text=True, encoding="utf-8",
                       errors="replace", timeout=60)
    print(w.stdout or "", end="")
    if w.stderr:
        print(w.stderr, file=sys.stderr)
    return w.returncode


if __name__ == "__main__":
    sys.exit(main())