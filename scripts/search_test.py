#!/usr/bin/env python3
"""搜索面板回归：真实点击 #btn-search 打开面板（空查询只有快捷入口），再输入查询词后必须渲染出结果行。

做法：MATE_VERIFY_SHOT + MATE_VERIFY_UI_CLICK / MATE_VERIFY_UI_TYPE —— 应用在抓帧前真实点击按钮、对输入框设 value
并派发 input 事件（verify_hooks.cpp 的探针，只对文件名含 dom0 的快照执行），DOM 报告带出 search 字段。
查询词用 ASCII 的 "windows"：匹配内置动作"Windows 设置"，不依赖本机装了什么应用，也避开环境变量的 ANSI 编码问题。
覆盖 renderer/js/search.js 的 open / renderQuickEntries / renderSearch 链路；2026-01-01 拆出该模块时这条路径还没有自动化覆盖。
隔离 userData（SMOKE_USERDATA），不读写真实配置。
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "bin")
EXE = os.path.join(BIN, "MateTV.exe")
OUT = os.path.join(ROOT, "build", "search_test")


def capture(userdata, tag, extra):
    """启动一次（抓帧后应用自行退出），返回 DOM 报告里的 search 字段；失败返回 (None, 原因)。"""
    png = os.path.join(OUT, tag + "_dom0.png")  # 文件名须含 dom0：UI 探针只对 dom0 执行
    dom = png + ".json"
    for stale in (png, dom):  # 先删旧产物，避免读到上一轮的报告
        if os.path.exists(stale):
            os.remove(stale)
    env = dict(os.environ, SMOKE_TEST="1", SMOKE_USERDATA=userdata, MATE_VERIFY_SHOT=png,
               MATE_VERIFY_EXIT="1", MATE_VERIFY_UI_CLICK="#btn-search", **extra)
    try:
        subprocess.run([EXE], cwd=BIN, env=env, timeout=90)
    except subprocess.TimeoutExpired:
        return None, "timeout 应用未在 90s 内退出（抓帧 / DOM 报告没发生）"
    if not os.path.exists(dom):
        return None, "noreport 没有 DOM 报告: " + dom
    with open(dom, encoding="utf-8") as f:
        report = json.load(f)
    if isinstance(report, str):  # DOM 快照是"JSON 字符串里再套 JSON"，必须解两次（同 evals/verify.py load_dom）
        report = json.loads(report)
    return (report or {}).get("search"), ""


def main():
    if not os.path.exists(EXE):
        sys.exit("缺少 bin/MateTV.exe，先跑 py -3.11 -B scripts/build.py")
    os.makedirs(OUT, exist_ok=True)
    ud = tempfile.mkdtemp(prefix="matetv_search_")
    fail = 0
    try:
        # 1) 空查询：面板打开、焦点进入输入框、只有快捷入口、没有结果行（设计行为：有输入才出结果）
        s, why = capture(ud, "empty", {})
        ok = bool(s) and s.get("open") is True and s.get("focus") == "search-input" \
            and int(s.get("quick") or 0) >= 1 and int(s.get("items") or 0) == 0
        print("%s search.empty %s%s" % ("OK  " if ok else "FAIL", s if s else why, "" if ok else ""))
        fail += 0 if ok else 1
        # 2) 输入 "windows"：必须出现结果行（内置动作 "Windows 设置"，与机器无关）
        s, why = capture(ud, "typed", {"MATE_VERIFY_UI_TYPE": "#search-input=windows"})
        ok = bool(s) and s.get("open") is True and int(s.get("items") or 0) >= 1
        print("%s search.typed %s%s" % ("OK  " if ok else "FAIL", s if s else why, "" if ok else ""))
        fail += 0 if ok else 1
        print("SUMMARY search_failures=%d" % fail)
        return 0 if fail == 0 else 1
    finally:
        shutil.rmtree(ud, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
