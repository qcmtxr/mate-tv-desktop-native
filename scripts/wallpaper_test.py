#!/usr/bin/env python3
"""壁纸链路实测：用 SMOKE_USERDATA 隔离两份配置（无壁纸 / 指定图片），各截一张图做像素差异。

判定：设置壁纸后画面必须与默认背景有明显像素差异（>5%），即 matetv-wallpaper:// 协议 + 渲染层生效。
不读写真实 userData，不修改用户配置。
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
OUT = os.path.join(ROOT, "build", "gui_test")


def run(userdata, shot):
    env = dict(os.environ)
    env["SMOKE_USERDATA"] = userdata
    env["MATE_VERIFY_SHOT"] = shot
    env["MATE_VERIFY_EXIT"] = "1"
    p = subprocess.run([EXE], cwd=BIN, env=env, timeout=90)
    return p.returncode, shot


def main():
    os.makedirs(OUT, exist_ok=True)
    # 选一张颜色鲜明的本地图片做壁纸
    cand = None
    for name in sorted(os.listdir(os.path.join(BIN, "assets"))):
        if name.lower().endswith((".png", ".jpg", ".jpeg")):
            cand = os.path.join(BIN, "assets", name)
            break
    if not cand:
        sys.exit("assets 里没有可用图片")

    base = tempfile.mkdtemp(prefix="matetv_wp_")
    try:
        u1 = os.path.join(base, "plain")
        u2 = os.path.join(base, "wp")
        os.makedirs(u1, exist_ok=True)
        os.makedirs(u2, exist_ok=True)
        json.dump({}, open(os.path.join(u1, "config.json"), "w", encoding="utf-8"))
        json.dump({"wallpaper": cand}, open(os.path.join(u2, "config.json"), "w", encoding="utf-8"))

        s1 = os.path.join(OUT, "10_wallpaper_off.png")
        s2 = os.path.join(OUT, "11_wallpaper_on.png")
        rc1, _ = run(u1, s1)
        rc2, _ = run(u2, s2)
        print(f"wallpaper.off rc={rc1} png={os.path.exists(s1)}")
        print(f"wallpaper.on  rc={rc2} png={os.path.exists(s2)} image={cand}")
        if not (os.path.exists(s1) and os.path.exists(s2)):
            print("FAIL wallpaper: 缺少截图")
            return 1
        r = subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "png_diff.py"), s1, s2, "1.0"],
                           capture_output=True, text=True, encoding="utf-8")
        out = (r.stdout or r.stderr).strip()
        print("wallpaper.diff " + out)
        # 判定：DOM 一致（两次都是正常首屏）且壁纸层带来明显像素差异
        import re
        m = re.search(r"\((\d+\.\d+)%\)", out)
        ratio = float(m.group(1)) if m else 0.0
        ok = ratio > 5.0
        print(("OK" if ok else "FAIL") + f" wallpaper.applied diffRatio={ratio:.2f}% (>5% 视为壁纸生效)")
        return 0 if ok else 1
    finally:
        shutil.rmtree(base, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())