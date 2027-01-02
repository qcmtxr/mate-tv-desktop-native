#!/usr/bin/env python3
"""交互内核回归：整理模式进出、右键菜单打开 —— 通过 verify 探针真实点击 / 派发 contextmenu，再从 DOM 报告读回。

做法：MATE_VERIFY_SHOT + MATE_VERIFY_UI_CLICK / MATE_VERIFY_UI_CTX（verify_hooks.cpp 的探针，只对文件名含 dom0 的
快照执行；多个目标用 ';' 分隔、按顺序执行）。覆盖 renderer/js/app.js 交互内核里的 enterOrganize / exitOrganize /
showMenu / document 级 contextmenu 委托（[data-tv-menu] → __tvMenu）；这段内核此前没有任何自动化覆盖。
隔离 userData（SMOKE_USERDATA），不读写真实配置。
"""
import json
import os
import re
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
        # 摘要打印：排序字段只留前 3 项（全量数组刷屏，断言用的原始值在 build/kernel_test/*_dom0.png.json）
        shown = dict(ui) if ui else why
        for k in ("dockOrder", "folderOrder"):
            if isinstance(shown, dict) and shown.get(k):
                shown[k] = shown[k][:3] + ["…%d 项" % len(ui[k])]
        if isinstance(shown, dict) and shown.get("dockWave"):
            shown["dockWave"] = "%d 项" % len(ui["dockWave"])
        print("%s kernel.%s %s" % ("OK  " if ok else "FAIL", name, shown))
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
        # 5) 整理态下 Dock 内拖拽排序：0 号项拖到 2 号项中心（指针序列探针驱动 startDrag→moveDrag→finishDrag）。
        #    断言相对顺序而非绝对路径（appsData.dock 随本机安装变化）：占位让位后新序应为 [旧1, 旧2, 旧0, ...]。
        #    Dock 不足 3 项时跳过（环境不具备，不算失败）。
        pre_r, pre_why = capture(ud, "dock_pre", {"MATE_VERIFY_UI_CLICK": "#set-organize"})
        pre = (pre_r or {}).get("ui", {}).get("dockOrder") or []
        if len(pre) < 3:
            print("SKIP kernel.dock-drag dock 项不足 3 个（%d），环境不具备" % len(pre))
        else:
            r, why = capture(ud, "dock_drag", {"MATE_VERIFY_UI_CLICK": "#set-organize",
                             "MATE_VERIFY_UI_DRAG": "#dock-freq [data-path]@0>#dock-freq [data-path]@2"})
            post = (r or {}).get("ui", {}).get("dockOrder") or []
            check("dock-drag", r, why, lambda ui, t: len(post) == len(pre) and post[0] == pre[1]
                  and post[1] == pre[2] and post[2] == pre[0])
        # 6) 追光光标跟手：mouse/touch 指针移动到 (x,y) 后内联 transform 必须与输入坐标逐像素一致
        #    （无插值/无滞后：连续两跳后读到的就是最后落点）；触屏抬起（touchup）后应隐藏。
        def check_glow(name, report, why, cond):
            nonlocal fail
            g = (report or {}).get("glow")
            ok = bool(g) and cond(g)
            print("%s kernel.%s %s" % ("OK  " if ok else "FAIL", name, g if g else why))
            fail += 0 if ok else 1
        r, why = capture(ud, "glow_mouse", {"MATE_VERIFY_UI_MOVE": "mouse:300,200;mouse:800,500"})
        check_glow("glow-mouse", r, why, lambda g: g.get("transform") == "translate3d(800px, 500px, 0px)"
                   and "is-visible" in (g.get("cls") or ""))
        r, why = capture(ud, "glow_touch", {"MATE_VERIFY_UI_MOVE": "touch:640,360"})
        check_glow("glow-touch", r, why, lambda g: g.get("transform") == "translate3d(640px, 360px, 0px)"
                   and "is-visible" in (g.get("cls") or ""))
        r, why = capture(ud, "glow_touchup", {"MATE_VERIFY_UI_MOVE": "touch:640,360;touchup:640,360"})
        check_glow("glow-touchup", r, why, lambda g: "is-visible" not in (g.get("cls") or ""))
        # 7) 波纹 Dock（参考 smooth 玻璃岛）：光标在 1 号图标上时它和 0 号都放大（中心更大），移开后内联样式全清回基线
        pre = ((capture(ud, "dock_wave_pre", {})[0] or {}).get("ui") or {}).get("dockWave") or []
        def dws(u):
            return [float(m.group(1)) if m else 1.0 for m in
                    (re.search(r"scale\(([\d.]+)\)", it[2]) for it in (u.get("dockWave") or [])[:2])]
        if len(pre) < 2:
            print("SKIP kernel.dock-wave dock 项不足 2 个")
        else:
            mx, my = pre[1][0], pre[1][1]
            r, why = capture(ud, "dock_wave", {"MATE_VERIFY_UI_MOVE": "mouse:%d,%d" % (mx, my)})
            check("dock-wave", r, why, lambda ui, t: dws(ui)[1] >= 1.2 and dws(ui)[0] > 1.05 and dws(ui)[1] > dws(ui)[0])
            r, why = capture(ud, "dock_wave_out", {"MATE_VERIFY_UI_MOVE": "mouse:%d,%d;mouse:8,8" % (mx, my)})
            check("dock-wave-release", r, why, lambda ui, t: bool(ui.get("dockWave")) and "scale(1.26)" in ui["dockWave"][1][2])
            # 非指针退出：鼠标在图标 1 放大后，键盘式 el.click() 进入整理态，内联 transform 必须同步清空
            r, why = capture(ud, "dock_wave_org", {"MATE_VERIFY_UI_MOVE": "mouse:%d,%d;click:#set-organize" % (mx, my)})
            check("dock-wave-organize-clear", r, why,
                  lambda ui, t: ui.get("organizing") is True and bool(ui.get("dockWave")) and all(it[2] == "" for it in ui["dockWave"]))
        r, why = capture(ud, "dock_hop", {"MATE_VERIFY_UI_CLICK": "#dock-all"})
        check("dock-hop", r, why, lambda ui, t: (ui.get("dockHops") or 0) >= 1)
        print("SUMMARY kernel_failures=%d" % fail)
        return 0 if fail == 0 else 1
    finally:
        shutil.rmtree(ud, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
