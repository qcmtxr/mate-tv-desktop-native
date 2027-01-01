#!/usr/bin/env python3
"""交互内核回归：整理模式进出、右键菜单打开 —— 通过 verify 探针真实点击 / 派发 contextmenu，再从 DOM 报告读回。

做法：MATE_VERIFY_SHOT + MATE_VERIFY_UI_CLICK / MATE_VERIFY_UI_CTX（verify_hooks.cpp 的探针，只对文件名含 dom0 的
快照执行；多个目标用 ';' 分隔、按顺序执行）。覆盖 renderer/js/app.js 交互内核里的 enterOrganize / exitOrganize /
showMenu / document 级 contextmenu 委托（[data-tv-menu] → __tvMenu）；这段内核此前没有任何自动化覆盖。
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
OUT = os.path.join(ROOT, "build", "kernel_test")


def capture(userdata, tag, extra):
    """启动一次（抓帧后应用自行退出），返回 (DOM 报告 dict, 失败原因)。"""
    png = os.path.join(OUT, tag + "_dom0.png")  # 文件名须含 dom0：UI 探针只对 dom0 执行
    dom = png + ".json"
    for stale in (png, dom):  # 先删旧产物，避免读到上一轮的报告
        if os.path.exists(stale):
            os.remove(stale)
    env = dict(os.environ, SMOKE_TEST="1", SMOKE_USERDATA=userdata, MATE_VERIFY_SHOT=png, MATE_VERIFY_EXIT="1", **extra)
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
    return report or {}, ""


def main():
    if not os.path.exists(EXE):
        sys.exit("缺少 bin/MateTV.exe，先跑 py -3.11 -B scripts/build.py")
    os.makedirs(OUT, exist_ok=True)
    ud = tempfile.mkdtemp(prefix="matetv_kernel_")
    fail = 0

    def check(name, report, why, cond):
        nonlocal fail
        ui = (report or {}).get("ui")
        ok = bool(ui) and cond(ui, (report or {}).get("toast") or "")
        print("%s kernel.%s %s%s" % ("OK  " if ok else "FAIL", name, ui if ui else why, ""))
        fail += 0 if ok else 1

    try:
        # 1) 设置里"进入整理"：整理态 + 整理栏可见 + 提示语
        r, why = capture(ud, "organize_enter", {"MATE_VERIFY_UI_CLICK": "#set-organize"})
        check("organize-enter", r, why, lambda ui, t: ui.get("organizing") is True and ui.get("organizeBar") is True
              and "整理桌面" in t)
        # 2) 进入整理 → 点"完成"：整理态退出、整理栏收起（同一帧内两步，验证 ';' 多目标）
        r, why = capture(ud, "organize_exit", {"MATE_VERIFY_UI_CLICK": "#set-organize;#ob-done"})
        check("organize-exit", r, why, lambda ui, t: ui.get("organizing") is False and ui.get("organizeBar") is False
              and "已保存" in t)
        # 3) 时间天气区右键：菜单打开且菜单项正确（刷新天气 / 删除时间天气）
        r, why = capture(ud, "menu_hero", {"MATE_VERIFY_UI_CTX": "#hero"})
        check("menu-hero", r, why, lambda ui, t: ui.get("menuOpen") is True
              and (ui.get("menuLabels") or "") == "刷新天气|删除时间天气")
        # 4) 首页卡片右键（"#id [attr]" 语法，走 document 级 contextmenu 委托 → __tvMenu → openHomeCardMenu）：
        #    卡片菜单项（"删除卡片" 对音乐卡 / 文件夹卡都有；"打开 X" 的 X 取决于本机装了什么，不断言）
        r, why = capture(ud, "menu_card", {"MATE_VERIFY_UI_CTX": "#home-row [data-tv-menu]"})
        check("menu-card", r, why, lambda ui, t: ui.get("menuOpen") is True and int(ui.get("menuItems") or 0) >= 2
              and "删除卡片" in (ui.get("menuLabels") or ""))
        print("SUMMARY kernel_failures=%d" % fail)
        return 0 if fail == 0 else 1
    finally:
        shutil.rmtree(ud, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
