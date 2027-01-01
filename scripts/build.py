#!/usr/bin/env python3
"""Build MateTV C++20 + Win32 + WebView2 host with MinGW-w64 GCC 14.

Layered source layout (see ARCHITECTURE in the final report):
  src/common/            Layer 0 共享原语
  src/script_runtime/    Layer 1 QuickJS + ModuleLoader + NodeCompatibility
  src/host/              Layer 2 Win32 / WebView2 / 原生助手进程
  src/bridge/            Layer 3 WebView ⇄ QuickJS ⇄ Native 通信
  src/main.cpp           组合根（装配各层并启动）

Usage:
  python scripts/build.py                 # build + stage bin/
  python scripts/build.py --compiler DIR  # override mingw bin dir containing g++.exe/gcc.exe
"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def default_gcc_bin():
    if len(sys.argv) > 1 and sys.argv[1] == "--compiler":
        if len(sys.argv) < 3 or not sys.argv[2]:
            sys.exit("usage: build.py --compiler <mingw64/bin dir>")
        return sys.argv[2]
    cand = os.path.normpath(os.path.join(ROOT, "..", ".toolchain", "mingw64", "bin"))
    if os.path.exists(os.path.join(cand, "g++.exe")):
        return cand
    return r"D:\mingw64\bin" if os.path.exists(r"D:\mingw64\bin\g++.exe") else ""


GCBIN = default_gcc_bin()
GCC = os.path.join(GCBIN, "gcc.exe")
GXX = os.path.join(GCBIN, "g++.exe")

BUILD = os.path.join(ROOT, "build")
BIN = os.path.join(ROOT, "bin")
LAYERS = ("runtime", "host", "bridge")
OBJ = {name: os.path.join(BUILD, "obj", name) for name in LAYERS}
for d in list(OBJ.values()) + [BIN, os.path.join(BIN, "js"), os.path.join(BIN, "scripts")]:
    os.makedirs(d, exist_ok=True)

QJS_DIR = os.path.join(ROOT, "third_party", "quickjs")
WV_INC = os.path.join(ROOT, "third_party", "webview2", "include")

# 每个分层一个目标目录，编译产物按层归置，便于定位依赖方向
LAYER_SOURCES = {
    "runtime": [
        os.path.join(ROOT, "src", "script_runtime", "js_engine.cpp"),
        os.path.join(ROOT, "src", "script_runtime", "module_loader.cpp"),
    ],
    "host": [
        os.path.join(ROOT, "src", "host", "host_app.cpp"),
        os.path.join(ROOT, "src", "host", "window_manager.cpp"),
        os.path.join(ROOT, "src", "host", "tray_manager.cpp"),
        os.path.join(ROOT, "src", "host", "system_manager.cpp"),
        os.path.join(ROOT, "src", "host", "media_manager.cpp"),
        os.path.join(ROOT, "src", "host", "native_helper.cpp"),
        os.path.join(ROOT, "src", "host", "webview_host.cpp"),
        os.path.join(ROOT, "src", "host", "verify_hooks.cpp"),
    ],
    "bridge": [
        os.path.join(ROOT, "src", "bridge", "bridge.cpp"),
        os.path.join(ROOT, "src", "bridge", "js_native_bridge.cpp"),
        os.path.join(ROOT, "src", "bridge", "webview_bridge.cpp"),
    ],
}
MAIN_SRC = os.path.join(ROOT, "src", "main.cpp")


def run(cmd):
    print("[build]", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=ROOT)
    if r.returncode != 0:
        sys.exit(r.returncode)


# 1. Prepare JS modules (宿主端业务模块 → bin/js/modules)
run([sys.executable, os.path.join(ROOT, "scripts", "prepare_js.py")])

# 2. Compile QuickJS as C (core + dtoa + regexp + unicode + cutils; no libc module)
qjs_cflags = [
    "-std=gnu11", "-O2", "-DCONFIG_VERSION=\"2026-06-04\"",
    "-D_CRT_SECURE_NO_WARNINGS", "-D_GNU_SOURCE",
    "-fwrapv", "-funsigned-char", "-fno-strict-aliasing",
    "-msse2", "-mfpmath=sse", "-w",
]
qjs_objs = []
for name in ["quickjs", "dtoa", "libregexp", "libunicode", "cutils"]:
    obj = os.path.join(OBJ["runtime"], "qjs_" + name + ".o")
    qjs_objs.append(obj)
    run([GCC] + qjs_cflags + ["-I", QJS_DIR, "-c", os.path.join(QJS_DIR, name + ".c"), "-o", obj])

# 3. Compile native helper (matetv-helper.exe) with C++20
helper_src_dir = os.path.join(ROOT, "native", "helper")
helper_cpps = [os.path.join(helper_src_dir, f) for f in ("main.cpp", "sysinfo.cpp", "smtc.cpp")]
run([
    GXX, "-std=c++20", "-O2", "-Wall", "-Wno-unused-parameter", "-Wno-cast-function-type",
    "-I", helper_src_dir, *helper_cpps,
    "-o", os.path.join(BIN, "scripts", "matetv-helper.exe"),
    "-lole32", "-loleaut32", "-luuid", "-lsetupapi", "-lcfgmgr32", "-lwlanapi", "-lwbemuuid",
    "-ldbghelp", "-lwindowscodecs",
    "-static",
])

# 4. Compile the layered host (C++20)
app_cflags = [
    "-std=c++20", "-O2", "-Wall", "-Wno-unused-parameter", "-DUNICODE", "-D_UNICODE",
    "-D_CRT_SECURE_NO_WARNINGS",
    "-I", WV_INC, "-I", QJS_DIR,
]
app_objs = []


def compile_layer(layer, sources):
    objs = []
    for src in sources:
        obj = os.path.join(OBJ[layer], os.path.basename(src)[:-4] + ".o")
        objs.append(obj)
        run([GXX] + app_cflags + ["-c", src, "-o", obj])
    return objs


app_objs += compile_layer("runtime", LAYER_SOURCES["runtime"])
app_objs += compile_layer("host", LAYER_SOURCES["host"])
app_objs += compile_layer("bridge", LAYER_SOURCES["bridge"])

main_obj = os.path.join(OBJ["runtime"], "main.o")
run([GXX] + app_cflags + ["-c", MAIN_SRC, "-o", main_obj])
app_objs.append(main_obj)

exe_path = os.path.join(BIN, "MateTV.exe")
run([
    GXX, "-std=c++20", "-O2", *app_objs, *qjs_objs,
    "-o", exe_path, "-mwindows",
    "-luser32", "-lole32", "-loleaut32", "-luuid", "-lshlwapi", "-lshell32", "-ladvapi32",
    "-lgdi32", "-ldwmapi", "-lbcrypt", "-lwinhttp", "-lm", "-lpthread", "-loleaut32",
    "-static",
])

# 5. Stage runtime files into bin/
shutil.copyfile(os.path.join(ROOT, "third_party", "webview2", "bin", "WebView2Loader.dll"),
                os.path.join(BIN, "WebView2Loader.dll"))

# 5.1 Node 兼容层 → bin/js/nodecompat/
nc_src = os.path.join(ROOT, "src", "script_runtime", "node_compat")
nc_dst = os.path.join(BIN, "js", "nodecompat")
if os.path.exists(nc_dst):
    shutil.rmtree(nc_dst)
shutil.copytree(nc_src, nc_dst)

# 5.2 宿主端组合根 → bin/js/main_host.js
shutil.copyfile(os.path.join(ROOT, "src", "script_runtime", "host_app", "main_host.js"),
                os.path.join(BIN, "js", "main_host.js"))

# 5.3 Web 层桥接脚本 → bin/js/bridge.js
shutil.copyfile(os.path.join(ROOT, "src", "bridge", "web", "bridge.js"),
                os.path.join(BIN, "js", "bridge.js"))

for asset in ("renderer", "assets"):
    dst_dir = os.path.join(BIN, asset)
    if os.path.exists(dst_dir):
        shutil.rmtree(dst_dir)
    shutil.copytree(os.path.join(ROOT, asset), dst_dir)

# Convenience launcher at repo root
# 文本模式 + 显式 CRLF 翻译：原先把 "\r\n" 交给文本模式会再翻译一次，写出 "\r\r\n"
with open(os.path.join(ROOT, "启动原生版.bat"), "w", encoding="gbk", newline="\r\n") as f:
    f.write('@echo off\ncd /d "%~dp0bin"\nstart "" "%~dp0bin\\MateTV.exe"\n')

# 构建指纹：C++ / 原生助手 / QuickJS 源码 + 两个可执行文件的 sha256，check.py 用来判断
# bin/ 里的二进制是否落后于源码，package.py 打包前强制校验（build/ 不入库也不进发布包）。
import hashlib, json


def _sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _bin_manifest():
    sources = {}
    scan_roots = [
        ("src", (".cpp", ".h")),
        ("native", (".cpp", ".h")),
        ("third_party/quickjs", (".c", ".h")),
    ]
    for base, exts in scan_roots:
        for dp, dn, fn in os.walk(os.path.join(ROOT, base)):
            dn[:] = sorted(d for d in dn if d != "__pycache__")
            for f in sorted(fn):
                if f.lower().endswith(exts):
                    full = os.path.join(dp, f)
                    sources[os.path.relpath(full, ROOT).replace("\\", "/")] = _sha256_file(full)
    dll = os.path.join(ROOT, "third_party", "webview2", "bin", "WebView2Loader.dll")
    if os.path.isfile(dll):
        sources["third_party/webview2/bin/WebView2Loader.dll"] = _sha256_file(dll)
    return {
        "sources": sources,
        "outputs": {
            "bin/MateTV.exe": _sha256_file(exe_path),
            "bin/scripts/matetv-helper.exe": _sha256_file(os.path.join(BIN, "scripts", "matetv-helper.exe")),
            "bin/WebView2Loader.dll": _sha256_file(os.path.join(BIN, "WebView2Loader.dll")),
        },
    }


_manifest_path = os.path.join(BUILD, "manifest-bin.json")
with open(_manifest_path, "w", encoding="utf-8") as _f:
    json.dump(_bin_manifest(), _f, ensure_ascii=False, indent=2, sort_keys=True)

print("[build] SUCCESS ->", exe_path)
