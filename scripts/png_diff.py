#!/usr/bin/env python3
"""像素级 PNG 对比（不依赖 PIL）：支持 RGB8 / RGBA8、行过滤 0（本项目 png_util 的编码格式）。

用法: python scripts/png_diff.py a.png b.png [容差比例]
输出: 尺寸、不同像素数、差异比例、最大通道差；差异比例 > 容差时返回 1。
"""
import struct
import sys
import zlib


def read_png(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit(f"{path}: not a PNG")
    pos, w, h, bitdepth, color, idat = 8, 0, 0, 0, 0, []
    while pos < len(data):
        (ln,) = struct.unpack(">I", data[pos:pos + 4])
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, bitdepth, color = struct.unpack(">IIBB", body[:10])
        elif typ == b"IDAT":
            idat.append(body)
        elif typ == b"IEND":
            break
    if bitdepth != 8 or color not in (2, 6):
        raise SystemExit(f"{path}: 仅支持 RGB8/RGBA8（bitdepth={bitdepth} color={color}）")
    ch = 3 if color == 2 else 4
    raw = zlib.decompress(b"".join(idat))
    stride = w * ch + 1
    if len(raw) != stride * h:
        raise SystemExit(f"{path}: raw size mismatch")
    pixels = bytearray(w * h * ch)
    prev = bytearray(w * ch)
    for y in range(h):
        row = raw[y * stride:(y + 1) * stride]
        ft = row[0]
        cur = bytearray(row[1:])
        if ft == 1:      # Sub
            for i in range(ch, len(cur)):
                cur[i] = (cur[i] + cur[i - ch]) & 0xFF
        elif ft == 2:    # Up
            for i in range(len(cur)):
                cur[i] = (cur[i] + prev[i]) & 0xFF
        elif ft == 3:    # Average
            for i in range(len(cur)):
                left = cur[i - ch] if i >= ch else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ft == 4:    # Paeth
            for i in range(len(cur)):
                a = cur[i - ch] if i >= ch else 0
                b = prev[i]
                c = prev[i - ch] if i >= ch else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (cur[i] + pr) & 0xFF
        elif ft != 0:
            raise SystemExit(f"{path}: 未知行过滤 {ft}")
        pixels[y * w * ch:(y + 1) * w * ch] = cur
        prev = cur
    return w, h, ch, pixels


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    tol = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
    w1, h1, c1, p1 = read_png(sys.argv[1])
    w2, h2, c2, p2 = read_png(sys.argv[2])
    if (w1, h1) != (w2, h2):
        print(f"FAIL size {w1}x{h1} vs {w2}x{h2}")
        return 1
    ch = min(c1, c2)
    diff_px = 0
    max_delta = 0
    total = w1 * h1
    for i in range(total):
        a, b = i * c1, i * c2
        if p1[a:a + ch] != p2[b:b + ch]:
            diff_px += 1
            for k in range(ch):
                d = abs(p1[a + k] - p2[b + k])
                if d > max_delta:
                    max_delta = d
    ratio = diff_px / total if total else 0.0
    verdict = "OK" if ratio <= tol else "FAIL"
    print(f"{verdict} pixels={w1}x{h1} diff={diff_px}/{total} ({ratio * 100:.4f}%) "
          f"maxChannelDelta={max_delta} tol={tol * 100:.4f}%")
    return 0 if ratio <= tol else 1


if __name__ == "__main__":
    sys.exit(main())