#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""MateTV Desktop —— 测试套件统一入口（零依赖）。取代只存在于 gitignored build/ 的 run_suite.ps1（仅覆盖 6/11）。

用法
    py -3.11 -B scripts/run_tests.py              # 默认集 = core + unit（先 py -3.11 -B scripts/build.py）
    py -3.11 -B scripts/run_tests.py --all        # 追加 extra：其余 recovery 用例 + GUI 交互（会抢焦点）

口径
    顺序执行（各测试都会拉起 / 杀掉 MateTV.exe，不能并行）；判定只看退出码——13 个入口失败时均退出非零（ps1 显式 exit 1
    或 ErrorActionPreference=Stop；py 由 main() 返回码经 sys.exit 传出）。子进程输出按 bytes 捕获再 decode(errors="replace")，
    不用 text=True：taskkill 的 GBK 输出在 PYTHONUTF8=1 下会触发 UnicodeDecodeError（evals/verify.py kill_stray 的已知问题）。
    退出码：0 全过；1 有失败；2 只有跳过（缺前置）或没选中任何测试（--only 按名称选，--all 含 extra）。
"""
import argparse
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PS = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File"]
PY = [sys.executable, "-B"]
KILL = ["taskkill", "/F", "/IM", "MateTV.exe", "/IM", "matetv-helper.exe"]
# (名称, 分组, "脚本 参数", 超时秒)。分组：core 需 bin/；unit 需 bin/ + build/obj + g++；extra 仅 --all
TESTS = [
    ("smoke", "core", "smoke_test.ps1", 120), ("settings-persist", "core", "settings_persist_test.ps1 -Case all", 300),
    ("recovery-browser", "core", "recovery_test.ps1 -Case browser", 240), ("recovery-gaveup", "core", "recovery_test.ps1 -Case gaveup", 240),
    ("chinese-path", "core", "chinese_path_test.ps1", 180), ("bridge-missing", "core", "bridge_missing_rebuild_test.ps1", 240),
    ("helper-crash-restart", "core", "crash_restart_test.ps1", 120), ("smtc-status", "core", "smtc_status_test.py", 60),
    ("wallpaper", "core", "wallpaper_test.py", 120), ("search", "core", "search_test.py", 120),
    ("kernel", "core", "kernel_test.py", 240),
    ("host-unit", "unit", "host_test.py", 300),
    ("node-compat", "unit", "nc_test.py", 300), ("gui-interaction", "extra", "gui_interaction_test.ps1", 300),
] + [("recovery-" + c, "extra", "recovery_test.ps1 -Case " + c, 240) for c in "render browser-close repeat gpu normal settings settings-race".split()]
NEED = {"core": "bin/MateTV.exe", "unit": "build/obj/host/native_helper.o", "extra": "bin/MateTV.exe"}

def run_one(name, spec, timeout, outdir):
    subprocess.run(KILL, capture_output=True, timeout=20)
    script, *args = spec.split()
    cmd = (PS if script.endswith(".ps1") else PY) + [os.path.join(ROOT, "scripts", script), *args]
    t0 = time.time()
    try:
        p = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        code, out = p.returncode, p.stdout
    except subprocess.TimeoutExpired as e:
        code, out = -1, (e.stdout or b"") + b"\n[run_tests] TIMEOUT after %ds\n" % timeout
    subprocess.run(KILL, capture_output=True, timeout=20)
    with open(os.path.join(outdir, name + ".log"), "wb") as f:
        f.write(out)
    return code, time.time() - t0, out.decode("utf-8", "replace").strip()

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    ap.add_argument("--all", action="store_true")
    a = ap.parse_args()
    only = set(x.strip() for x in a.only.split(",") if x.strip())
    todo = [t for t in TESTS if (not only or t[0] in only) and (a.all or t[1] != "extra")]
    if not todo:
        print("没有选中任何测试。可用名称：\n  " + "\n  ".join("%s (%s)" % (n, g) for n, g, _, _ in TESTS))
        return 2
    outdir = os.path.join(ROOT, "build", "tests")
    os.makedirs(outdir, exist_ok=True)
    res = {"PASS": [], "FAIL": [], "SKIP": []}
    for name, group, spec, timeout in todo:
        missing = "" if os.path.exists(os.path.join(ROOT, *NEED[group].split("/"))) else NEED[group]
        code, sec, text = (-2, 0.0, "缺 " + missing + "，先跑 py -3.11 -B scripts/build.py") if missing else run_one(name, spec, timeout, outdir)
        tag = {0: "PASS", -2: "SKIP"}.get(code, "FAIL")
        res[tag].append(name)
        print("%s %-22s %6.1fs  exit=%d  %s" % (tag, name, sec, code, text.splitlines()[-1] if code else ""))
        if code not in (0, -2):
            print("\n".join("    " + l for l in text.splitlines()[-12:]))
    print("\nSUMMARY pass=%d fail=%d skip=%d  logs=%s%s" % (len(res["PASS"]), len(res["FAIL"]), len(res["SKIP"]), outdir,
          ("\nFAILED: " + ", ".join(res["FAIL"])) if res["FAIL"] else ""))
    return 1 if res["FAIL"] else (2 if res["SKIP"] else 0)

if __name__ == "__main__":
    sys.exit(main())
