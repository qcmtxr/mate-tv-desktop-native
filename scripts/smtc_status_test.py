#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""SMTC 播放状态语义回归测试。

背景：会话播放状态是 Windows.Media.Control.GlobalSystemMediaTransportControlsSessionPlaybackStatus
（Closed=0 Opened=1 Changing=2 Stopped=3 Playing=4 Paused=5），不是旧版
Windows.Media.MediaPlaybackStatus（Closed=0 Changing=1 Stopped=2 Playing=3 Paused=4）。
历史实现误用后者，导致"正在播放"(4)被判成 paused、"已停止"(3)被判成 playing。
本测试通过助手的 statusmap 自测钩子断言"状态数值 → 对外状态名"的映射，
不需要真的有媒体在播放。实测校准：cloudmusic.exe 播放中 PlaybackStatus=4(Playing)。

用法：python scripts/smtc_status_test.py
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "bin", "scripts", "matetv-helper.exe")

# GlobalSystemMediaTransportControlsSessionPlaybackStatus（Windows.Media.Control）
# Opened(1)＝会话已建立未播放，按中性 stopped 对外
EXPECT = {0: "none", 1: "stopped", 2: "changing", 3: "stopped", 4: "playing", 5: "paused", 6: "unknown"}


def main():
    if not os.path.exists(EXE):
        print("smtc_status_test: 缺少 %s（先 python scripts/build.py）" % EXE)
        return 2
    lines = ["statusmap %d" % n for n in sorted(EXPECT)] + ["quit"]
    r = subprocess.run([EXE], input="\n".join(lines) + "\n",
                       capture_output=True, text=True, timeout=60)
    got = {}
    for line in (r.stdout or "").splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[0] == "statusmap":
            got[int(parts[1])] = parts[2]
    fail = 0
    for n in sorted(EXPECT):
        actual = got.get(n)
        ok = actual == EXPECT[n]
        if not ok:
            fail += 1
        print("%s statusmap %d -> %s (期望 %s)" % ("OK  " if ok else "FAIL", n, actual, EXPECT[n]))
    print("SUMMARY smtc_status_failures=%d" % fail)
    return 0 if fail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
