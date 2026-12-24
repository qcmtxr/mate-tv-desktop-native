#!/usr/bin/env python3
"""画面特征探针（不依赖 PIL）：判断截图是"原生失败提示"还是"正常界面"。

原生失败提示的画面特征是确定的：整块深色背景（RGB 24,26,29）+ 少量浅色文字。
正常界面（壁纸 + 卡片）不会有这个分布，所以用亮度分布即可区分，不需要与参考帧做像素对齐
（PrintWindow 抓的帧和 CapturePreview 抓的帧渲染路径不同，直接比像素会误判）。

用法: python scripts/png_probe.py shot.png
输出: 一行 JSON，字段见下；--expect fail-screen|normal 时额外给出 VERDICT 并影响退出码。
"""
import json
import sys

from png_diff import read_png


def probe(path):
    w, h, ch, px = read_png(path)
    total = w * h
    if not total:
        return {"path": path, "width": 0, "height": 0, "error": "empty"}
    luma_sum = 0
    dark = 0
    bright = 0
    for i in range(total):
        o = i * ch
        # 整数近似 BT.601，够用且快
        y = (px[o] * 77 + px[o + 1] * 150 + px[o + 2] * 29) >> 8
        luma_sum += y
        if y < 60:
            dark += 1
        elif y > 150:
            bright += 1
    # 主色占比（4x4 降采样）：原生提示是整块填充的纯色，占比接近 1；
    # 即便是很暗的壁纸也会有渐变与图案，占比明显更低。这一项用来区分"纯色提示"与"暗壁纸"。
    counts = {}
    step = 4
    sampled = 0
    for yy in range(0, h, step):
        row = yy * w
        for xx in range(0, w, step):
            o = (row + xx) * ch
            key = (px[o], px[o + 1], px[o + 2])
            counts[key] = counts.get(key, 0) + 1
            sampled += 1
    dominant = max(counts.values()) if counts else 0
    return {
        "path": path,
        "width": w,
        "height": h,
        "meanLuma": round(luma_sum / total, 2),
        "darkRatio": round(dark / total, 4),
        "brightPixels": bright,
        "brightRatio": round(bright / total, 5),
        "dominantRatio": round(dominant / sampled, 4) if sampled else 0.0,
    }


def classify(r):
    # 失败提示 = 大片纯色深底 + 一定数量的浅色文字，且文字不会铺满整屏。
    # dominantRatio 是关键：暗壁纸有纹理，达不到纯色填充的水平。
    if (r["darkRatio"] >= 0.85 and r["dominantRatio"] >= 0.80 and r["brightPixels"] >= 1500
            and r["brightRatio"] <= 0.08):
        return "fail-screen"
    return "normal"


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not args:
        raise SystemExit(__doc__)
    expect = None
    for i, a in enumerate(sys.argv):
        if a == "--expect" and i + 1 < len(sys.argv):
            expect = sys.argv[i + 1]
    r = probe(args[0])
    r["class"] = classify(r)
    print(json.dumps(r, ensure_ascii=False))
    if expect:
        got = r["class"]
        if expect == "not-normal":
            expect = "fail-screen"
        ok = got == expect
        print(f"{'OK' if ok else 'FAIL'} expect={expect} got={got}")
        return 0 if ok else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())