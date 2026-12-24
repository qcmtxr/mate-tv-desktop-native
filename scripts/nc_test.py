#!/usr/bin/env python3
"""NodeCompatibility / 宿主模块差分测试台驱动。

编译 scripts/nc_test/harness.cpp（复用 build/obj 下真实的 QuickJS、ScriptRuntime、
ModuleLoader 与 SystemManager），在真实 QuickJS 上跑 bin/js 的兼容层与宿主业务模块，
用 scripts/nc_test/cases.js 的 Node 语义断言做差分。仅窗口/网络使用桩。

用法：
  python scripts/nc_test.py            # 编译（按需）+ 运行
  python scripts/nc_test.py --rebuild  # 强制重编译
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
RUNTIME_OBJ = os.path.join(BUILD, "obj", "runtime")
HOST_OBJ = os.path.join(BUILD, "obj", "host")
QJS = os.path.join(ROOT, "third_party", "quickjs")
OUT = os.path.join(BUILD, "nc_test")
EXE = os.path.join(OUT, "nc_test.exe")
SRC = os.path.join(ROOT, "scripts", "nc_test", "harness.cpp")
CASES = os.path.join(ROOT, "scripts", "nc_test", "cases.js")
BIN = os.path.join(ROOT, "bin")
LNK = os.path.join(OUT, "nc_target.lnk")
LNK_TARGET = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "notepad.exe")

OBJS = [os.path.join(RUNTIME_OBJ, n) for n in
        ("js_engine.o", "module_loader.o", "qjs_quickjs.o", "qjs_dtoa.o",
         "qjs_libregexp.o", "qjs_libunicode.o", "qjs_cutils.o")] + \
       [os.path.join(HOST_OBJ, "system_manager.o")]


def gxx():
    for c in (os.path.join(os.path.dirname(ROOT), ".toolchain", "mingw64", "bin", "g++.exe"),
              r"D:\mingw64\bin\g++.exe"):
        if os.path.exists(c):
            return c
    sys.exit("g++ not found")


def build(force):
    os.makedirs(OUT, exist_ok=True)
    missing = [o for o in OBJS if not os.path.exists(o)]
    if missing:
        sys.exit("缺少构建产物，先跑 python scripts/build.py: " + ", ".join(missing))
    if not force and os.path.exists(EXE) and os.path.getmtime(EXE) > max(
            [os.path.getmtime(SRC)] + [os.path.getmtime(o) for o in OBJS]):
        return
    cmd = [gxx(), "-std=c++20", "-O2", "-DUNICODE", "-D_UNICODE", "-D_CRT_SECURE_NO_WARNINGS",
           "-I", QJS, "-I", os.path.join(ROOT, "src"),
           SRC, *OBJS, "-o", EXE,
           "-lbcrypt", "-lole32", "-loleaut32", "-luuid", "-luser32", "-lshlwapi",
           "-lshell32", "-ladvapi32", "-lgdi32", "-lwinhttp", "-lm", "-lpthread",
           "-static", "-Wl,--allow-multiple-definition"]
    print("[nc_test] compile", flush=True)
    if subprocess.run(cmd, cwd=ROOT).returncode != 0:
        sys.exit("harness compile failed")


def make_lnk():
    """生成一个已知目标的 .lnk，用于验证宿主端 LNK 解析（Buffer 切片路径）。"""
    if os.path.exists(LNK):
        return
    ps = (
        "$ws = New-Object -ComObject WScript.Shell; "
        f"$s = $ws.CreateShortcut('{LNK}'); "
        f"$s.TargetPath = '{LNK_TARGET}'; "
        "$s.Save()"
    )
    subprocess.run(["powershell", "-NoProfile", "-Command", ps], check=False, capture_output=True)


LNK_LIST = os.path.join(OUT, "lnk_list.json")


def make_lnk_list():
    """用 WScript.Shell 取真实快捷方式的目标路径作为期望值，供 JS 侧解析结果差分。"""
    ps = r'''
$ws = New-Object -ComObject WScript.Shell
$roots = @(
  (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"),
  (Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs")
)
$out = New-Object System.Collections.ArrayList
foreach ($r in $roots) {
  if (-not (Test-Path $r)) { continue }
  Get-ChildItem -LiteralPath $r -Recurse -Filter *.lnk -ErrorAction SilentlyContinue | ForEach-Object {
    try {
      $t = $ws.CreateShortcut($_.FullName).TargetPath
      if ($t) { [void]$out.Add(@{ p = $_.FullName; t = $t }) }
    } catch { }
  }
}
$json = $out | ConvertTo-Json -Compress; [System.IO.File]::WriteAllText('LNKOUT', $json, (New-Object System.Text.UTF8Encoding($false)))
'''
    ps = ps.replace("LNKOUT", LNK_LIST)
    subprocess.run(["powershell", "-NoProfile", "-Command", ps], check=False, capture_output=True)


def run():
    env = dict(os.environ)
    env["NC_HTTP_BODY_LEN"] = "200000"   # >64KB，强制 https 走多块分发
    env["NC_LNK_PATH"] = LNK
    env["NC_LNK_TARGET"] = LNK_TARGET
    env["NC_LNK_LIST"] = LNK_LIST
    p = subprocess.run([EXE, BIN, CASES], capture_output=True, text=True, encoding="utf-8",
                       errors="replace", env=env, timeout=300)
    print(p.stdout or "", end="")
    if p.stderr:
        print(p.stderr, file=sys.stderr)
    return p.returncode


if __name__ == "__main__":
    build("--rebuild" in sys.argv)
    make_lnk()
    make_lnk_list()
    sys.exit(run())