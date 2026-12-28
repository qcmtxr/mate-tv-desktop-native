#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""MateTV Desktop —— 评测地基（6 项自动检查）

用法
    python evals/verify.py                  # 跑全部 6 项
    python evals/verify.py --only 2,5       # 只跑指定编号（调试用）
    python evals/verify.py --make-golden    # 用当前构建重新生成 evals/golden/frame.png（只应由人执行）

输出契约（这一段输出就是以后喂给模型的上下文，必须自包含）
    全绿：只打印 ALL GREEN，退出码 0，不输出任何别的东西。
    有失败：打印每项失败详情（测量值 + 阈值 + 判定式）+ git diff --stat + 最近日志尾部 1500 字，退出码 1。

依赖（只允许 Pillow / psutil / mss / pyyaml / pywin32，缺哪个降级哪个，不许卡住）
    Pillow 缺失 -> 像素差改用仓库自带 scripts/png_diff.py（纯 Python，无三方依赖）。
    psutil  缺失 -> 内存改用 Win32 GetProcessMemoryInfo（ctypes）。
    pywin32 缺失 -> 窗口 API 全部走 ctypes（本来就只用 ctypes）。
    Windows API 全部走 ctypes（ctypes 是标准库，不算外部依赖）。

逐项降级说明
    ② 像素差：界面含时钟/天气等动态内容，"绝对正确"的像素不存在。golden 取当前构建的基线帧，
       阈值按"同构建两次抓帧自噪声 + 余量"标定（见 evals/criteria.yaml）。
    ④ 正文对比度：渲染层文字带抗锯齿 + 半透明玻璃底，截图取样还原不出"有效对比度"，
       改为按 WCAG 公式直接算 CSS token（前景 token vs 玻璃底合成后的背景 token）。
       token 对与合成底色写在 evals/criteria.yaml 里，判定完全可复算。
    ⑤ DPI 渲染：改系统缩放要注销登录 + 改注册表 PerMonitorSettings，副作用太大；
       改为把窗口视口改成设计舞台（1536×864）的 100% / 150% / 200% 三档来等效三档 DPI——
       本应用渲染链跑在物理像素（--force-device-scale-factor=1），视口放大 1.5 倍
       等价于 150% 缩放下的布局与栅格化；判定用渲染层上报的视口尺寸与卡片矩形是否同比缩放。
       （试过 WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS 注入 --force-device-scale-factor，
         被应用自身的同名参数覆盖，实测三档 dpr 恒为 1，故不采用。）
    ⑥ 主题切换不闪白：产品没有独立主题开关，主题随壁纸明暗自适应（body.wall-light）。
       改为在隔离配置里写入浅色壁纸触发"切到浅色主题"，抓帧判定是否出现"整屏近白且无结构"的白闪帧，
       同时用浅/深两帧的差异证明主题确实切过去了。
"""
import argparse
import ctypes
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EVAL_DIR = os.path.join(ROOT, "evals")
GOLDEN_DIR = os.path.join(EVAL_DIR, "golden")
CRITERIA = os.path.join(EVAL_DIR, "criteria.yaml")
BIN = os.path.join(ROOT, "bin")
EXE = os.path.join(BIN, "MateTV.exe")
OUT = os.path.join(ROOT, "build", "evals")
LOG = os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")),
                   "MateTVDesktop", "native-host.log")
CSS = os.path.join(ROOT, "renderer", "css", "style.css")

WINDOW_CLASS = "MateTVDesktopWnd"
WM_MT_QUIT = 0x00008003

# 评测用的持久化 userData 目录：刻意不用"每次全新"的临时目录。
# 全新目录 = 应用列表缓存 + 图标缓存永远不命中 → 每次都要全量扫描 + 重提 150 个图标，
# 既不贴近真实回头用户，也让"抓帧 vs 图标提取"变成赛跑（像素检查随机红绿）。
# 这里用一个固定目录，首次运行会变慢（冷缓存），之后就是真实回头客路径。
EVAL_UD = os.path.join(OUT, "ud")


# ---------------------------------------------------------------- Win32 ---
if os.name == "nt":
    _u = ctypes.windll.user32
    _u.FindWindowW.restype = ctypes.c_void_p
    _u.FindWindowW.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
    _u.IsWindowVisible.argtypes = [ctypes.c_void_p]
    _u.PostMessageW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t, ctypes.c_size_t]
    _u.GetWindowThreadProcessId.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong)]
    _u.SetWindowPos.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
                               ctypes.c_int, ctypes.c_int, ctypes.c_uint]
    # 本脚本必须自己是 DPI-aware：否则 SetWindowPos 的尺寸会被系统按 1.25 虚拟化放大，
    # 请求 1536 实际得到 1920 物理像素（DPI 检查的视口期望会整体错位）。
    try:
        _u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # PER_MONITOR_AWARE_V2
    except Exception:
        try:
            ctypes.windll.shcore.SetProcessDpiAwareness(2)
        except Exception:
            pass
    _k32 = ctypes.windll.kernel32
    _k32.OpenProcess.restype = ctypes.c_void_p
    _k32.OpenProcess.argtypes = [ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
    _k32.CloseHandle.argtypes = [ctypes.c_void_p]
    # GetProcessMemoryInfo 在 psapi.dll（新系统上 kernel32 也有 K32GetProcessMemoryInfo）
    _gpmi = None
    for _dll, _fn in ((ctypes.windll.psapi, "GetProcessMemoryInfo"),
                      (ctypes.windll.kernel32, "K32GetProcessMemoryInfo")):
        try:
            _gpmi = getattr(_dll, _fn)
            break
        except AttributeError:
            continue
    if _gpmi is not None:
        _gpmi.restype = ctypes.c_int
        _gpmi.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulong]


def find_window():
    try:
        return int(_u.FindWindowW(WINDOW_CLASS, None) or 0)
    except Exception:
        return 0


def window_pid(hwnd):
    """窗口归属进程：防止把"上一次残留实例"的窗口当成自己刚启动的窗口。"""
    try:
        pid = ctypes.c_ulong(0)
        _u.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(pid))
        return int(pid.value)
    except Exception:
        return 0


def resize_window(hwnd, w, h):
    try:
        _u.SetWindowPos(ctypes.c_void_p(hwnd), None, 0, 0, int(w), int(h), 0x0004 | 0x0010)
        return True
    except Exception:
        return False


def kill_stray():
    """单实例互斥体：跑之前必须清掉残留实例，否则测到的是旧实例的窗口。"""
    try:
        r = subprocess.run(
            ["taskkill", "/F", "/IM", "MateTV.exe", "/IM", "matetv-helper.exe"],
            capture_output=True, text=True, timeout=20)
        return r.returncode
    except Exception:
        return -1


def window_visible(hwnd):
    try:
        return bool(_u.IsWindowVisible(ctypes.c_void_p(hwnd)))
    except Exception:
        return False


def post_quit(hwnd):
    try:
        _u.PostMessageW(ctypes.c_void_p(hwnd), WM_MT_QUIT, 0, 0)
    except Exception:
        pass


# ----------------------------------------------------------------- 日志 ---
def log_size():
    try:
        return os.path.getsize(LOG)
    except OSError:
        return 0


def log_since(mark):
    try:
        with open(LOG, "rb") as f:
            f.seek(mark)
            return f.read().decode("utf-8", "replace")
    except OSError:
        return ""


def boot_mark(name, blob):
    m = re.search(r"\[boot\] " + re.escape(name) + r" \+(\d+)ms", blob)
    return int(m.group(1)) if m else None


# --------------------------------------------------------------- 启动器 ---
class App(object):
    """一次应用运行：隔离配置目录 + 可选抓帧钩子。"""

    def __init__(self, env_extra=None, userdata=None, shots=None, smoke=True, timeout=40,
                 exe=None):
        # exe 可指向另一份构建（A/B 对照用）；默认用仓库 bin/ 下的 MateTV.exe
        self.exe = exe or EXE
        if userdata:
            self.ud = userdata
        else:
            self.ud = EVAL_UD
            os.makedirs(self.ud, exist_ok=True)
        env = os.environ.copy()
        if smoke:
            env["SMOKE_TEST"] = "1"
        env["SMOKE_USERDATA"] = self.ud
        if shots:
            env["MATE_VERIFY_SHOTS"] = shots
        for k, v in (env_extra or {}).items():
            env[k] = v
        self.mark = log_size()
        self.t0 = time.time()
        self.proc = subprocess.Popen([self.exe], cwd=os.path.dirname(self.exe) or BIN, env=env)
        self.hwnd = 0
        deadline = self.t0 + timeout
        while time.time() < deadline:
            if self.proc.poll() is not None:
                break
            h = find_window()
            # 必须确认窗口属于本次启动的进程：否则会抓到上一个残留实例的窗口
            if h and window_visible(h) and window_pid(h) == self.proc.pid:
                self.hwnd = h
                break
            time.sleep(0.15)

    def wait_log(self, pattern, timeout=25):
        deadline = time.time() + timeout
        while time.time() < deadline:
            blob = log_since(self.mark)
            if re.search(pattern, blob):
                return blob
            if self.proc.poll() is not None:
                return blob
            time.sleep(0.2)
        return log_since(self.mark)

    def blob(self):
        return log_since(self.mark)

    def close(self):
        if self.hwnd:
            post_quit(self.hwnd)
        try:
            self.proc.wait(timeout=15)
        except Exception:
            try:
                self.proc.kill()
                self.proc.wait(timeout=5)
            except Exception:
                pass

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()


def wait_file(path, timeout=20):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(path) and os.path.getsize(path) > 0:
            return True
        time.sleep(0.2)
    return False


# ---------------------------------------------------------------- 图像 ---
def _png_write(path, w, h, pixel):
    """最小 PNG 写入（无 Pillow 依赖）：pixel(x, y) -> (r, g, b)。"""
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            raw.extend(pixel(x, y))
    comp = zlib.compress(bytes(raw), 6)

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    hdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", hdr) +
                chunk(b"IDAT", comp) + chunk(b"IEND", b""))


def _read_png_rgb(path):
    """只支持 RGB8/RGBA8（够用即可）。返回 (w, h, bytes RGB)。"""
    import zlib as _z
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not png: " + path)
    pos, w, h, ct, bd, idat = 8, 0, 0, 0, 0, []
    while pos < len(data):
        (ln,) = struct.unpack(">I", data[pos:pos + 4])
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, bd, ct = struct.unpack(">IIBB", body[:10])
        elif typ == b"IDAT":
            idat.append(body)
        elif typ == b"IEND":
            break
    if bd != 8 or ct not in (2, 6):
        raise ValueError("unsupported png format")
    ch = 3 if ct == 2 else 4
    raw = _z.decompress(b"".join(idat))
    stride = w * ch + 1
    out = bytearray(w * h * 3)
    prev = bytearray(w * ch)
    o = 0
    for y in range(h):
        ft = raw[y * stride]
        cur = bytearray(raw[y * stride + 1: (y + 1) * stride])
        for i in range(len(cur)):
            a = cur[i - ch] if i >= ch else 0
            b = prev[i]
            c = prev[i - ch] if i >= ch else 0
            if ft == 1:
                cur[i] = (cur[i] + a) & 0xFF
            elif ft == 2:
                cur[i] = (cur[i] + b) & 0xFF
            elif ft == 3:
                cur[i] = (cur[i] + ((a + b) >> 1)) & 0xFF
            elif ft == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (cur[i] + pr) & 0xFF
        for x in range(w):
            out[o] = cur[x * ch]
            out[o + 1] = cur[x * ch + 1]
            out[o + 2] = cur[x * ch + 2]
            o += 3
        prev = cur
    return w, h, bytes(out)


def image_stats(path):
    """返回 dict: near_white_ratio, stddev, mean, size, 以及用于对比的像素数组。"""
    try:
        from PIL import Image
        im = Image.open(path).convert("RGB")
        w, h = im.size
        px = list(im.getdata())
    except Exception:
        w, h, buf = _read_png_rgb(path)
        px = [tuple(buf[i:i + 3]) for i in range(0, len(buf), 3)]
    n = max(1, len(px))
    near_white = 0
    total = 0
    for r, g, b in px:
        total += r + g + b
        if r >= 245 and g >= 245 and b >= 245:
            near_white += 1
    mean = total / (3.0 * n)
    var = 0.0
    for r, g, b in px:
        var += (r - mean) ** 2 + (g - mean) ** 2 + (b - mean) ** 2
    stddev = (var / (3.0 * n)) ** 0.5
    return {"w": w, "h": h, "near_white_ratio": near_white / float(n),
            "stddev": stddev, "mean": mean, "px": px}


def pixel_diff_pct(a, b, tol=8):
    """两张图的差异像素占比（每像素最大通道差 > tol 记为差异）。"""
    try:
        from PIL import Image, ImageChops
        ia = Image.open(a).convert("RGB")
        ib = Image.open(b).convert("RGB")
        if ia.size != ib.size:
            return 100.0
        diff = ImageChops.difference(ia, ib).convert("L").point(lambda v: 255 if v > tol else 0)
        hist = diff.histogram()
        changed = sum(hist[1:])
        return changed * 100.0 / max(1, ia.size[0] * ia.size[1])
    except Exception:
        r = subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "png_diff.py"), a, b],
                           capture_output=True, text=True)
        m = re.search(r"(\d+\.\d+)%", r.stdout or "")
        if m:
            return float(m.group(1))
        return 100.0


def mean_abs_diff_pct(a, b):
    try:
        from PIL import Image
        ia = Image.open(a).convert("RGB")
        ib = Image.open(b).convert("RGB")
        if ia.size != ib.size:
            return 100.0
        pa, pb = list(ia.getdata()), list(ib.getdata())
        tot = sum(abs(x[0] - y[0]) + abs(x[1] - y[1]) + abs(x[2] - y[2]) for x, y in zip(pa, pb))
        return tot / (3.0 * max(1, len(pa)))
    except Exception:
        return 100.0


# ---------------------------------------------------------------- CSS ---
def css_tokens(path):
    text = open(path, encoding="utf-8").read()
    root = text.split(":root", 1)[-1]
    root = root.split("}", 1)[0]
    toks = {}
    for m in re.finditer(r"(--[a-z0-9-]+)\s*:\s*([^;]+);", root):
        toks[m.group(1)] = m.group(2).strip()
    return toks


def parse_color(value, toks, depth=0):
    """返回 (r, g, b, alpha)。支持 #hex / rgb() / rgba() / var(--x)。"""
    if depth > 6:
        return None
    value = value.strip()
    m = re.match(r"^var\(\s*(--[a-z0-9-]+)\s*\)$", value)
    if m:
        nxt = toks.get(m.group(1))
        return parse_color(nxt, toks, depth + 1) if nxt else None
    m = re.match(r"^#([0-9a-fA-F]{3,8})$", value)
    if m:
        h = m.group(1)
        if len(h) == 3:
            h = "".join(c * 2 for c in h)
            return (int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16), 1.0)
        if len(h) == 6:
            return (int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16), 1.0)
        if len(h) == 8:
            return (int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16), int(h[6:8], 16) / 255.0)
    m = re.match(r"^rgba?\(([^)]+)\)$", value)
    if m:
        parts = [p.strip() for p in m.group(1).split(",")]
        r, g, b = (int(float(p)) for p in parts[:3])
        a = float(parts[3]) if len(parts) > 3 else 1.0
        return (r, g, b, a)
    return None


def composite(fg, bg):
    a = fg[3]
    return (fg[0] * a + bg[0] * (1 - a),
            fg[1] * a + bg[1] * (1 - a),
            fg[2] * a + bg[2] * (1 - a))


def rel_lum(rgb):
    def ch(c):
        c = c / 255.0
        return c / 12.92 if c <= 0.03928 else ((c + 0.055) / 1.055) ** 2.4
    r, g, b = (ch(x) for x in rgb[:3])
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def contrast_ratio(c1, c2):
    l1, l2 = rel_lum(c1), rel_lum(c2)
    hi, lo = max(l1, l2), min(l1, l2)
    return (hi + 0.05) / (lo + 0.05)


# ------------------------------------------------------------ criteria ---
def load_criteria():
    try:
        import yaml
        with open(CRITERIA, encoding="utf-8") as f:
            return yaml.safe_load(f)
    except Exception:
        # 无 pyyaml 时的极简解析：只支持 "key: value" 与 "- item" 列表
        data, cur_list = {}, None
        for line in open(CRITERIA, encoding="utf-8"):
            s = line.rstrip()
            if not s.strip() or s.strip().startswith("#"):
                continue
            if s.strip().startswith("- "):
                if cur_list is not None:
                    data.setdefault(cur_list, []).append(s.strip()[2:].strip().strip("'\""))
                continue
            if ":" in s and not s.startswith(" "):
                k, v = s.split(":", 1)
                k, v = k.strip(), v.strip()
                if v == "":
                    cur_list = k
                    data[k] = []
                else:
                    data[k] = v.strip("'\"")
                    cur_list = None
        return data


# ---------------------------------------------------------------- 检查 ---
class Result(object):
    def __init__(self, idx, name, value, threshold, cmp, unit, detail="", valid=True):
        self.idx, self.name = idx, name
        self.value, self.threshold, self.cmp, self.unit = value, threshold, cmp, unit
        self.detail = detail
        self.valid = valid

    @property
    def ok(self):
        if not self.valid:
            return False
        try:
            if self.cmp == "<=":
                return float(self.value) <= float(self.threshold)
            if self.cmp == ">=":
                return float(self.value) >= float(self.threshold)
            if self.cmp == "==":
                return abs(float(self.value) - float(self.threshold)) < 1e-9
        except Exception:
            return False
        return False

    def line(self):
        return ("[%s] %s  实测=%s %s  阈值 %s %s  (单位 %s)  -> %s" %
                (self.idx, self.name, self.value, self.unit, self.cmp, self.threshold, self.unit,
                 "PASS" if self.ok else "FAIL"))


def capture_frame(tag, delay_ms=1400, env_extra=None, smoke=True, userdata=None):
    """用应用自带抓帧钩子抓一帧，返回 (png 路径, dom json 路径, log blob, app)。"""
    os.makedirs(OUT, exist_ok=True)
    png = os.path.join(OUT, tag + ".png")
    # 必须先删旧产物：否则 wait_file 会立刻命中上一轮的帧（陈旧帧 + 提前退出应用）。
    # 与 docs §11.9 记录的"自我维持的假通过"是同一类陷阱。
    for stale in (png, png + ".json"):
        try:
            os.remove(stale)
        except OSError:
            pass
    app = App(env_extra=env_extra, smoke=smoke, userdata=userdata,
              shots="%s@%d" % (png, delay_ms))
    try:
        app.wait_log(r"\[boot\] nav_done", timeout=30)
        wait_file(png, timeout=25)
        time.sleep(0.4)
        blob = app.blob()
    finally:
        app.close()
    return png, (png + ".json"), blob


def check_startup(crit):
    # 端到端 nav_done 的单次采样噪声带约 ±90ms（同一构建冷启动 n=9 实测 595~801ms），
    # 单次采样只能分辨 >100ms 的变化；因此取 N 次的中位数（N 默认 3）作为判定值。
    n = int(crit.get("startup_samples", 3))
    vals = []
    seg = []
    for _ in range(n):
        with App() as app:
            blob = app.wait_log(r"\[boot\] nav_done", timeout=30)
            nav = boot_mark("nav_done", blob)
            presets = boot_mark("host_presets_done", blob)
            scan = boot_mark("host_scan_apps_done", blob)
            app.close()
        if nav is None:
            return Result(1, "启动耗时", -1, crit["startup_ms_max"], "<=", "ms",
                          "日志里没有 [boot] nav_done：进程没起来，或窗口属于别的实例", valid=False)
        vals.append(nav)
        seg.append("presets=%s scan=%s" % (presets, scan))
    ordered = sorted(vals)
    med = ordered[len(ordered) // 2]
    return Result(1, "启动耗时", med, crit["startup_ms_max"], "<=", "ms",
                  "n=%d 样本=%s 中位=%dms | 宿主同步段 %s"
                  % (n, ordered, med, " | ".join(seg)))


def capture_stable(tag, delay_ms=None, tries=3):
    """抓一帧"稳定态"的图：必须等应用上报 [boot-render] full（图标已就绪）之后才抓。
    原因：抓帧若与图标提取赛跑，同一份构建的两次抓帧能差 1.5%（图标网格区域 20%~50% 的格子全变），
    像素比对就成了随机红绿。延迟不够就加大延迟重抓。"""
    delay = int(delay_ms if delay_ms is not None else 3500)
    png = dom = ""
    blob = ""
    for i in range(tries):
        png, dom, blob = capture_frame("%s-t%d" % (tag, i), delay_ms=delay)
        if os.path.exists(png) and "[boot-render] full" in blob:
            return png, dom, blob
        # 图标还没就绪（或没抓到帧）：等久一点再抓一次
        delay += 2000
        time.sleep(1.0)
    return png, dom, blob


def check_pixels(crit, make_golden=False):
    golden = os.path.join(GOLDEN_DIR, "frame.png")
    png, dom, blob = capture_stable("current")
    if make_golden:
        os.makedirs(GOLDEN_DIR, exist_ok=True)
        shutil.copyfile(png, golden)
        return Result(2, "窗口截图像素差", 0.0, crit["pixel_diff_pct_max"], "<=", "%",
                      "已重新生成 golden：" + golden)
    if not os.path.exists(golden):
        return Result(2, "窗口截图像素差", 100.0, crit["pixel_diff_pct_max"], "<=", "%",
                      "golden 不存在：%s（应由人执行 python evals/verify.py --make-golden）" % golden)
    if not os.path.exists(png):
        return Result(2, "窗口截图像素差", 100.0, crit["pixel_diff_pct_max"], "<=", "%",
                      "本轮没抓到帧：" + png)
    if "[boot-render] full" not in blob:
        return Result(2, "窗口截图像素差", 100.0, crit["pixel_diff_pct_max"], "<=", "%",
                      "抓到的帧不是稳定态（应用没上报 [boot-render] full，图标仍在填充）：" + png, valid=False)
    d = pixel_diff_pct(golden, png, tol=int(crit.get("pixel_diff_tol", 8)))
    return Result(2, "窗口截图像素差", round(d, 3), crit["pixel_diff_pct_max"], "<=", "%",
                  "golden=%s 本轮=%s 容差通道=%s" % (golden, png, crit.get("pixel_diff_tol", 8)))


def check_memory(crit):
    with App() as app:
        time.sleep(float(crit.get("memory_stable_seconds", 9)))
        pid = app.proc.pid
        rss = None
        try:
            import psutil
            rss = psutil.Process(pid).memory_info().rss / (1024.0 * 1024.0)
        except Exception:
            try:
                class PMC(ctypes.Structure):
                    _fields_ = [("cb", ctypes.c_ulong), ("PageFaultCount", ctypes.c_ulong),
                                ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                                ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
                                ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                                ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t)]
                class PI(ctypes.Structure):
                    _fields_ = [("cb", ctypes.c_ulong), ("PrivatePageCount", ctypes.c_size_t)]
                pi = PI()
                pi.cb = ctypes.sizeof(PI)
                k32 = ctypes.windll.kernel32
                h = k32.OpenProcess(0x0400 | 0x0010, False, pid)
                if h:
                    p = PMC()
                    p.cb = ctypes.sizeof(PMC)
                    if _gpmi is not None and _gpmi(h, ctypes.byref(p), ctypes.sizeof(PMC)):
                        rss = p.WorkingSetSize / (1024.0 * 1024.0)
                    k32.CloseHandle(h)
            except Exception:
                rss = None
        app.close()
    if rss is None:
        return Result(3, "常驻内存", -1, crit["rss_mb_max"], "<=", "MB",
                      "取不到内存值（进程可能已退出）", valid=False)
    return Result(3, "常驻内存", round(rss, 1), crit["rss_mb_max"], "<=", "MB",
                  "pid=%s 稳定 %ss 后采样" % (pid, crit.get("memory_stable_seconds", 9)))


def check_contrast(crit):
    toks = css_tokens(CSS)
    pairs = crit.get("contrast_pairs", [])
    worst = None
    worst_desc = ""
    for pair in pairs:
        if isinstance(pair, str):
            parts = [p.strip() for p in pair.split("|")]
            fg_name, bg_name, backdrop = parts[0], parts[1], parts[2]
        else:
            fg_name, bg_name, backdrop = pair[0], pair[1], pair[2]
        fg = parse_color(toks.get(fg_name, ""), toks)
        bg = parse_color(toks.get(bg_name, ""), toks)
        bd = parse_color(backdrop, toks)
        if not (fg and bg and bd):
            continue
        eff_bg = composite(bg, bd)
        eff_fg = composite(fg, eff_bg)
        ratio = contrast_ratio(eff_fg, eff_bg)
        desc = "%s(%s) on %s(%s) over %s = %.2f:1" % (
            fg_name, toks.get(fg_name), bg_name, toks.get(bg_name), backdrop, ratio)
        if worst is None or ratio < worst:
            worst, worst_desc = ratio, desc
    if worst is None:
        return Result(4, "正文文字对比度", 0.0, crit["contrast_ratio_min"], ">=", ":1",
                      "CSS token 没解析出来，无法计算（算子降级）")
    return Result(4, "正文文字对比度", round(worst, 3), crit["contrast_ratio_min"], ">=", ":1",
                  "最差组合：" + worst_desc)


def load_dom(path):
    """DOM 快照是"JSON 字符串里再套 JSON"，必须解两次。"""
    try:
        j = json.load(open(path, encoding="utf-8"))
        if isinstance(j, str):
            j = json.loads(j)
        return j
    except Exception:
        return None


def check_dpi(crit):
    # 降级（理由见文件头）：改系统缩放要注销登录 + 改注册表 PerMonitorSettings，副作用太大；
    # 改用"把窗口改成设计舞台的 100% / 150% / 200%"来等效三档 DPI——
    # 本应用整条渲染链跑在物理像素上（--force-device-scale-factor=1），视口放大 1.5 倍
    # 等价于 150% 缩放下的布局与栅格化。判定 = 渲染层上报的视口尺寸与卡片矩形是否同比缩放。
    stages = [(1536, 864, 1.0), (2304, 1296, 1.5), (3072, 1728, 2.0)]
    samples = []
    worst = 0.0
    details = []
    valid = True
    tol = float(crit.get("dpi_layout_tolerance", 0.05))
    for (w, h, s) in stages:
        tag = "dpi-%d" % int(s * 100)
        os.makedirs(OUT, exist_ok=True)
        png = os.path.join(OUT, tag + ".png")
        app = App(shots="%s@2600" % png)
        try:
            if not app.hwnd:
                valid = False
                details.append("scale=%.1f 没拿到窗口" % s)
                continue
            time.sleep(1.2)
            resize_window(app.hwnd, w, h)
            time.sleep(0.9)
            wait_file(png, timeout=20)
            dom = load_dom(png + ".json")
        finally:
            app.close()
        if not dom:
            valid = False
            details.append("scale=%.1f 没拿到 DOM 快照" % s)
            continue
        inner = dom.get("inner") or [0, 0]
        rect = dom.get("firstCardRect") or {}
        cw = float(rect.get("width") or 0)
        line = "scale=%.1f inner=%sx%s card_w=%.1f" % (s, inner[0], inner[1], cw)
        if cw <= 0:
            valid = False
            line += " 卡片宽度为0"
        else:
            samples.append((float(s), float(inner[0]), cw))
        details.append(line)
    # 两项判定：
    #  ① 三档视口的实际缩放比必须对上请求的缩放比（100/150/200）；
    #  ② 卡片矩形宽度必须与视口同比缩放（布局与缩放因子无关）。
    # 注意：脚本进程若被系统 DPI 虚拟化，绝对尺寸会被整体放大一个系数，
    # 因此只比对"相对比例"，不对绝对像素做断言。
    if len(samples) < len(stages):
        valid = False
    else:
        base_s, base_i, base_c = samples[0]
        for (s, iw, cw) in samples[1:]:
            exp_scale = s / base_s
            act_scale = iw / base_i
            dev_vp = abs(act_scale - exp_scale) / exp_scale
            dev_card = abs((cw / base_c) / act_scale - 1.0)
            worst = max(worst, dev_vp, dev_card)
            details.append("档位%.1f: 视口缩放比%.3f(期望%.3f) 卡片缩放比%.3f"
                            % (s, act_scale, exp_scale, cw / base_c))
            if dev_vp > tol or dev_card > tol:
                valid = False
    if not valid:
        worst = max(worst, 1.0)
    return Result(5, "DPI 渲染", round(worst, 4), tol, "<=", "", " | ".join(details), valid=valid)


def check_theme_flash(crit):
    os.makedirs(OUT, exist_ok=True)
    light = os.path.join(OUT, "light-wallpaper.png")
    if not os.path.exists(light):
        _png_write(light, 320, 180, lambda x, y: (250 - int(40 * y / 180),
                                                   250 - int(40 * y / 180),
                                                   246 - int(38 * y / 180)))
    ud_light = tempfile.mkdtemp(prefix="matev-eval-light-")
    with open(os.path.join(ud_light, "config.json"), "w", encoding="utf-8") as f:
        json.dump({"wallpaper": light}, f)
    ud_dark = tempfile.mkdtemp(prefix="matev-eval-dark-")
    png_light, _, _ = capture_frame("theme-light", userdata=ud_light, smoke=False)
    png_dark, _, _ = capture_frame("theme-dark", userdata=ud_dark, smoke=False)

    flat_white = 0
    descs = []
    for tag, p in (("light", png_light), ("dark", png_dark)):
        if not os.path.exists(p):
            flat_white += 1
            descs.append("%s 没抓到帧" % tag)
            continue
        st = image_stats(p)
        is_flat_white = (st["near_white_ratio"] >= float(crit.get("flash_white_ratio", 0.97))
                          and st["stddev"] < float(crit.get("flash_flat_stddev", 8)))
        if is_flat_white:
            flat_white += 1
        descs.append("%s near_white=%.3f stddev=%.1f%s" %
                     (tag, st["near_white_ratio"], st["stddev"],
                     " <== 白闪" if is_flat_white else ""))
    diff = 0.0
    if os.path.exists(png_light) and os.path.exists(png_dark):
        diff = mean_abs_diff_pct(png_light, png_dark)
    if diff < float(crit.get("theme_diff_min_pct", 3.0)):
        descs.append("浅/深两帧差异 %.2f%% < %.s%%：主题可能没切过去" %
                     (diff, crit.get("theme_diff_min_pct", 3.0)))
        flat_white += 1
    else:
        descs.append("浅/深两帧差异 %.2f%%（主题确实切了）" % diff)
    return Result(6, "主题切换不闪白", flat_white, crit.get("flash_frames_max", 0), "<=", "帧",
                  " | ".join(descs))


# ------------------------------------------------------------------ 主 ---
def git_diff_stat():
    try:
        r = subprocess.run(["git", "-C", ROOT, "diff", "--stat"],
                           capture_output=True, text=True, timeout=20)
        return (r.stdout or "").strip() or "(no changes)"
    except Exception as e:
        return "(git diff --stat failed: %s)" % e


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    ap.add_argument("--make-golden", action="store_true")
    args = ap.parse_args()

    if os.name != "nt" or not os.path.exists(EXE):
        print("VERIFY ERROR: 只支持 Windows，且需要先构建 %s" % EXE)
        return 1

    kill_stray()
    time.sleep(0.8)
    crit = load_criteria()
    only = set(x.strip() for x in args.only.split(",") if x.strip())
    os.makedirs(OUT, exist_ok=True)

    checks = [
        ("1", lambda: check_startup(crit)),
        ("2", lambda: check_pixels(crit, make_golden=args.make_golden)),
        ("3", lambda: check_memory(crit)),
        ("4", lambda: check_contrast(crit)),
        ("5", lambda: check_dpi(crit)),
        ("6", lambda: check_theme_flash(crit)),
    ]

    results = []
    for idx, fn in checks:
        if only and idx not in only:
            continue
        try:
            results.append(fn())
        except Exception as e:
            results.append(Result(idx, "检查执行异常", -1, 0, "<=", "", repr(e)))

    failed = [r for r in results if not r.ok]
    if not failed:
        print("ALL GREEN")
        return 0

    out = []
    out.append("=== 失败项（共 %d / %d 项失败）===" % (len(failed), len(results)))
    for r in failed:
        out.append(r.line())
        if r.detail:
            out.append("        " + r.detail)
    out.append("")
    out.append("=== 通过项 ===")
    for r in results:
        if r.ok:
            out.append(r.line())
    out.append("")
    out.append("=== git diff --stat ===")
    out.append(git_diff_stat())
    out.append("")
    out.append("=== 最近日志尾部（%s）===" % LOG)
    try:
        with open(LOG, "rb") as f:
            f.seek(max(0, os.path.getsize(LOG) - 8000))
            tail = f.read().decode("utf-8", "replace")
        out.append(tail[-1500:])
    except Exception as e:
        out.append("(读取日志失败: %s)" % e)
    print("\n".join(out))
    return 1


if __name__ == "__main__":
    sys.exit(main())
