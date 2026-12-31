#!/usr/bin/env python3
"""把 bin/ 打包成绿色版发布包，并生成 SHA256SUMS.txt。

用法：python scripts/package.py
前提：先运行 python scripts/build.py 生成 bin/MateTV.exe 与 bin/scripts/matetv-helper.exe。
版本号从 src/script_runtime/host_app/main_host.js 的 APP_VERSION 读取，
说明文案来自 scripts/使用说明.txt（{VERSION} 占位符）。
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "bin")
DIST = os.path.join(ROOT, "dist")
VERSION_SRC = os.path.join(ROOT, "src", "script_runtime", "host_app", "main_host.js")
NOTES_SRC = os.path.join(ROOT, "scripts", "使用说明.txt")
EXCLUDE_DIRS = {"ebwebview", "__pycache__"}
EXCLUDE_SUFFIX = (".log", ".tmp", ".bak")


def read_version():
    with open(VERSION_SRC, encoding="utf-8") as f:
        m = re.search(r"const APP_VERSION\s*=\s*'([^']+)'", f.read())
    if not m:
        raise RuntimeError("无法从 main_host.js 解析 APP_VERSION")
    return m.group(1)


def collect_bin_files():
    files = []
    for dirpath, dirnames, filenames in os.walk(BIN):
        dirnames[:] = sorted(d for d in dirnames if d.lower() not in EXCLUDE_DIRS)
        for fn in sorted(filenames):
            if fn.lower().endswith(EXCLUDE_SUFFIX):
                continue
            full = os.path.join(dirpath, fn)
            rel = os.path.relpath(full, BIN).replace("\\", "/")
            files.append((rel, full))
    files.sort()
    return files


def preflight():
    """打包前强制跑 check.py：源码/bin 同步、构建指纹、语法、evals 未被改动，任一失败即中止。"""
    r = subprocess.run([sys.executable, "-B", os.path.join(ROOT, "scripts", "check.py")],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode != 0:
        print("[package] 打包前自检失败，已中止（先修好再打包）：")
        print((r.stdout or "") + (r.stderr or ""))
        return False
    return True


def main():
    version = read_version()
    for required in ("MateTV.exe", os.path.join("scripts", "matetv-helper.exe")):
        if not os.path.isfile(os.path.join(BIN, required)):
            print("[package] 缺少 %s，请先运行 python scripts/build.py" % required)
            return 1
    if not preflight():
        return 1

    os.makedirs(DIST, exist_ok=True)
    zip_name = "MateTV-%s-win64.zip" % version
    zip_path = os.path.join(DIST, zip_name)
    files = collect_bin_files()

    with open(NOTES_SRC, "r", encoding="utf-8-sig") as f:
        notes = f.read().replace("{VERSION}", version)
    notes_path = os.path.join(DIST, "使用说明.txt")
    with open(notes_path, "wb") as f:
        f.write(b"\xef\xbb\xbf" + notes.encode("utf-8"))

    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for rel, full in files:
            z.write(full, rel)
        z.writestr("启动 MateTV.bat", '@echo off\r\ncd /d "%~dp0"\r\nstart "" "MateTV.exe"\r\n')
        z.write(notes_path, "使用说明.txt")

    with open(zip_path, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest().upper()
    with open(os.path.join(DIST, "SHA256SUMS.txt"), "wb") as f:
        f.write(("%s  %s\r\n" % (digest, zip_name)).encode("ascii"))

    # 清掉旧版本安装包，避免 dist 里同时存在多个版本
    for fn in os.listdir(DIST):
        if fn.startswith("MateTV-") and fn.endswith("-win64.zip") and fn != zip_name:
            os.remove(os.path.join(DIST, fn))

    with zipfile.ZipFile(zip_path, "r") as z:
        bad = z.testzip()
        if bad:
            raise RuntimeError("压缩包损坏: %s" % bad)
        for rel, full in files:
            if z.read(rel) != open(full, "rb").read():
                raise RuntimeError("包内文件与 bin 不一致: %s" % rel)

    print("[package] %s (%d entries, %d bytes)" % (zip_path, len(files) + 2, os.path.getsize(zip_path)))
    print("[package] SHA256 %s" % digest)
    return 0


if __name__ == "__main__":
    sys.exit(main())
