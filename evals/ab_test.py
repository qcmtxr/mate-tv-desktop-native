#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""MateTV Desktop —— A/B 对照测量器（配 evals/verify.py 使用）

为什么需要它：端到端启动耗时（[boot] nav_done）的运行间噪声约 ±90ms，
同会话前后比会被漂移淹没，只有"两组独立取样 + 自噪声基线"才能判定改动是否有效。
用法：
    python evals/ab_test.py --a bin --b build/B --samples 5     # 两份构建对照
    python evals/ab_test.py --a bin --b bin --samples 5          # 自噪声基线（A vs A）
    python evals/ab_test.py --a bin --b build/B --samples 5 --noise-ms 90

参数：
    --a/--b   构建根目录（含 MateTV.exe / js / renderer / assets）或直接给 exe
    --samples 每组启动次数（默认 5，两组交替跑以抵消机器随时间的单调漂移）
    --noise-ms 判定门槛（默认 90 = 本机实测的端到端噪声带）；自噪声模式下忽略
    --metric  nav_done（默认，整页加载完成）| scan_apps（宿主同步段的应用扫描）

输出：每组样本 / 中位数 / IQR，A-B 差值，自噪声门槛与最终判定（可判定 / 不可判定）。
判定口径：|中位数A - 中位数B| > 噪声门槛 才算"这次改动有效"；否则判为不可判定。
"""
import argparse
import os
import shutil
import statistics
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import verify as V  # noqa: E402  （复用同一套启动/日志读取，保证口径一致）


def resolve_exe(p):
    p = os.path.abspath(p)
    if os.path.isdir(p):
        return os.path.join(p, "MateTV.exe")
    return p


def sample(exe, metric):
    """一次独立启动，返回该次的指标值（ms）。每次都用全新隔离 userData。"""
    ud = tempfile.mkdtemp(prefix="matev-ab-")
    try:
        app = V.App(exe=exe, userdata=ud)
        try:
            blob = app.wait_log(r"\[boot\] nav_done", timeout=30)
            v = V.boot_mark(metric, blob)
        finally:
            app.close()
        return v
    finally:
        shutil.rmtree(ud, ignore_errors=True)


def stats(xs):
    xs = sorted(xs)
    med = statistics.median(xs)
    q1 = statistics.median(xs[: len(xs) // 2]) if len(xs) > 1 else xs[0]
    q3 = statistics.median(xs[(len(xs) + 1) // 2:]) if len(xs) > 1 else xs[0]
    return med, q1, q3, min(xs), max(xs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", required=True)
    ap.add_argument("--b", required=True)
    ap.add_argument("--samples", type=int, default=5)
    ap.add_argument("--noise-ms", type=float, default=90.0)
    ap.add_argument("--metric", default="nav_done")
    args = ap.parse_args()

    exe_a, exe_b = resolve_exe(args.a), resolve_exe(args.b)
    for e in (exe_a, exe_b):
        if not os.path.exists(e):
            print("AB ERROR: 找不到 %s" % e)
            return 1

    V.kill_stray()
    time.sleep(0.8)

    a_vals, b_vals = [], []
    for i in range(args.samples):
        # 交替顺序：偶数轮 A 先，奇数轮 B 先，抵消机器随时间的单调漂移
        order = [("A", exe_a, a_vals), ("B", exe_b, b_vals)]
        if i % 2:
            order.reverse()
        for tag, exe, acc in order:
            v = sample(exe, args.metric)
            if v is None:
                print("AB ERROR: %s 那一轮没拿到 [boot] %s" % (tag, args.metric))
                return 1
            acc.append(v)
            print("[ab] round %d %s = %d ms" % (i + 1, tag, v))

    ma, q1a, q3a, mina, maxa = stats(a_vals)
    mb, q1b, q3b, minb, maxb = stats(b_vals)
    delta = mb - ma
    self_mode = os.path.abspath(exe_a) == os.path.abspath(exe_b)
    print("")
    print("metric=%s samples=%d  A=%s  B=%s" % (args.metric, args.samples, exe_a, exe_b))
    print("A: median=%d IQR=[%d,%d] min=%d max=%d  samples=%s" % (ma, q1a, q3a, mina, maxa, a_vals))
    print("B: median=%d IQR=[%d,%d] min=%d max=%d  samples=%s" % (mb, q1b, q3b, minb, maxb, b_vals))
    print("delta(B-A) = %+d ms" % delta)
    spread = max(maxa - mina, maxb - minb)
    print("组内极差 A=%d B=%d ms（同一份构建的极差就是本次会话的噪声下限）" % (maxa - mina, maxb - minb))
    if self_mode:
        print("自噪声基线（A vs A）= %d ms" % abs(delta))
        print("判定：这就是同构建的自差，可直接当作后续对照的噪声门槛")
        return 0
    thr = args.noise_ms
    if spread > thr:
        print("警告：组内极差 %d ms 已超过门槛 %d ms —— 本次样本本身不可靠，判定只看趋势" % (spread, thr))
    if abs(delta) > thr:
        print("判定：可判定 —— |%d| > 噪声门槛 %d ms，B 比 A %s %d ms" % (abs(delta), thr, "快" if delta < 0 else "慢", abs(delta)))
        return 0
    print("判定：不可判定 —— |%d| 未超过噪声门槛 %d ms（这次差异分辨不出来；要么改动无效，要么需要更多样本）" % (abs(delta), thr))
    return 0


if __name__ == "__main__":
    sys.exit(main())
