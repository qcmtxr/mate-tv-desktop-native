#!/usr/bin/env python3
"""把 PNG 等比缩到指定宽度，用于在受限环境下预览大截图（不依赖 PIL）。

用法: python scripts/png_thumb.py <in.png> <out.png> [目标宽度=960]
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
        raise SystemExit(f"{path}: 仅支持 RGB8/RGBA8")
    ch = 3 if color == 2 else 4
    raw = zlib.decompress(b"".join(idat))
    stride = w * ch + 1
    pixels = bytearray(w * h * ch)
    prev = bytearray(w * ch)
    for y in range(h):
        row = raw[y * stride:(y + 1) * stride]
        ft = row[0]
        cur = bytearray(row[1:])
        if ft == 1:
            for i in range(ch, len(cur)):
                cur[i] = (cur[i] + cur[i - ch]) & 0xFF
        elif ft == 2:
            for i in range(len(cur)):
                cur[i] = (cur[i] + prev[i]) & 0xFF
        elif ft == 3:
            for i in range(len(cur)):
                left = cur[i - ch] if i >= ch else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ft == 4:
            for i in range(len(cur)):
                a = cur[i - ch] if i >= ch else 0
                b = prev[i]
                c = prev[i - ch] if i >= ch else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (cur[i] + pr) & 0xFF
        elif ft != 0:
            raise SystemExit(f"unsupported filter {ft}")
        pixels[y * w * ch:(y + 1) * w * ch] = cur
        prev = cur
    return w, h, ch, pixels


def write_png(path, w, h, ch, pixels):
    color = 2 if ch == 3 else 6
    raw = bytearray()
    stride = w * ch
    for y in range(h):
        raw.append(0)
        raw += pixels[y * stride:(y + 1) * stride]

    def chunk(typ, body):
        return (struct.pack(">I", len(body)) + typ + body +
                struct.pack(">I", zlib.crc32(typ + body) & 0xFFFFFFFF))

    out = b"\x89PNG\r\n\x1a\n"
    out += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, color, 0, 0, 0))
    out += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    out += chunk(b"IEND", b"")
    open(path, "wb").write(out)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    target = int(sys.argv[3]) if len(sys.argv) > 3 else 960
    w, h, ch, pix = read_png(src)
    scale = max(1, (w + target - 1) // target)
    nw, nh = w // scale, h // scale
    out = bytearray(nw * nh * ch)
    for y in range(nh):
        for x in range(nw):
            acc = [0] * ch
            n = 0
            for dy in range(scale):
                base = ((y * scale + dy) * w + x * scale) * ch
                for dx in range(scale):
                    off = base + dx * ch
                    for c in range(ch):
                        acc[c] += pix[off + c]
                    n += 1
            o = (y * nw + x) * ch
            for c in range(ch):
                out[o + c] = acc[c] // n
    write_png(dst, nw, nh, ch, out)
    print(f"{dst}: {nw}x{nh} (scale {scale})")


if __name__ == "__main__":
    main()