#!/usr/bin/env python3
"""Generate QuickJS-compatible host modules from origin_main/ without touching UI.

Output layout (staged into bin/js):
  bin/js/modules/...        宿主端业务模块（来自 origin_main/，必要处做原生化改写）
  bin/js/nodecompat/...     Node 兼容层（由 build.py 从 src/script_runtime/node_compat 拷贝）
"""
import hashlib
import json
import os
import shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "origin_main")
DST = os.path.join(ROOT, "bin", "js", "modules")
OVERRIDES = os.path.join(ROOT, "src", "script_runtime", "host_app", "modules")
os.makedirs(DST, exist_ok=True)


def replace_span(text, start_marker, end_marker, replacement):
    i = text.find(start_marker)
    assert i >= 0, f"start marker not found: {start_marker}"
    j = text.find(end_marker, i + len(start_marker))
    assert j > i, f"end marker not found: {end_marker}"
    return text[:i] + replacement + text[j:]


# 原样模块（helper.js / win32.js 由宿主层自己提供，见下方 overrides）
for name in ["config.js", "t2s.js", "system.js", "media.js", "lyrics.js", "update.js"]:
    shutil.copyfile(os.path.join(SRC, name), os.path.join(DST, name))

apps = open(os.path.join(SRC, "apps.js"), encoding="utf-8").read()

apps = apps.replace("const koffi = require('koffi');\n", "")

apps = replace_span(apps, "        const out = Buffer.alloc(2084);\n        try { if (SHGetPathFromIDListW(info.pidl, out))",
                    "      }\n    }\n    if (JUNK_NAME.test(name))",
                    "        try { const tp = __native.pidlToPath(info.pidl); if (tp) tgt = tp; } catch { /* 解析失败按名称兜底 */ }\n")

apps = replace_span(apps, "  function ansiToString(buf) {", "  // .lnk 解析：",
                    "  function ansiToString(buf) { return __native.ansiToUtf8(buf) || ''; }\n\n")

reg_new = """  function registryApps() {
    const roots = [
      [0x80000002, 'SOFTWARE\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Uninstall'],
      [0x80000002, 'SOFTWARE\\\\WOW6432Node\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Uninstall'],
      [0x80000001, 'SOFTWARE\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Uninstall'],
    ];
    const out = [];
    const regStr = (root, sub, value) => {
      try { return __native.regGetValue(root, sub, value) || ''; } catch { return ''; }
    };
    const resolveRegTarget = (raw) => {
      let icon = (raw || '').trim().replace(/^"|"$/g, '');
      if (!icon) return null;
      const ci = icon.lastIndexOf(',');
      if (ci > 0 && /^-?\\d+$/.test(icon.slice(ci + 1).trim())) {
        icon = icon.slice(0, ci).replace(/^"|"$/g, '').trim();
      }
      icon = expandIconPath(icon) || icon;
      if (!/^[a-z]:[\\\\/]/i.test(icon)) return null;
      const ext = path.extname(icon).toLowerCase();
      let exe = icon, iconSrc = null;
      if (ext === '.ico') { exe = icon.slice(0, -4) + '.exe'; iconSrc = icon; }
      else if (!REG_LAUNCH_EXTS.has(ext)) return null;
      if (REG_BAD_EXE.test(exe) || REG_BAD_PATH.test(exe)) return null;
      try { if (!fs.statSync(exe).isFile()) return null; } catch { return null; }
      return { path: exe, icon: iconSrc };
    };
    for (const [root, base] of roots) {
      let keys = [];
      try { keys = __native.regEnumSubKeys(root, base, 600) || []; } catch { keys = []; }
      for (const key of keys) {
        if (!key) continue;
        const sub = base + '\\\\' + key;
        const display = regStr(root, sub, 'DisplayName').trim();
        if (!display || display.length > 60) continue;
        const target = resolveRegTarget(regStr(root, sub, 'DisplayIcon'));
        if (!target) continue;
        if (REG_JUNK_HARD.test(display)) continue;
        const name = display.replace(/\\s+\\d+(?:\\.\\d+)+.*$/, '').trim() || display;
        out.push(target.icon
          ? { name, fullName: display, path: target.path, icon: target.icon }
          : { name, fullName: display, path: target.path });
      }
    }
    return out;
  }
"""
apps = replace_span(apps, "  function registryApps() {", "  // 归一化只做大小写", reg_new + "  // 归一化只做大小写")

# Remove koffi native fn declarations block
apps = replace_span(apps, "  const user32 = koffi.load('user32.dll');", "  // ANSI 字节", "")

png_new = """  function pngEncode(w, h, rgba) {
    const u8 = __native.pngEncode(w, h, rgba);
    return u8 ? Buffer.from(u8) : Buffer.alloc(0);
  }

"""
apps = replace_span(apps, "  function pngEncode(w, h, rgba) {", "  // HICON → PNG Buffer", png_new + "  // HICON → PNG Buffer")

icon_wraps = """  function iconPngFor(file, index = 0) {
    const u8 = __native.iconPngFor(file, index);
    return u8 ? Buffer.from(u8) : null;
  }

"""
apps = replace_span(apps, "  function hiconToPng(hicon) {", "  // shell 图标解析兑底", icon_wraps + "  // shell 图标解析兑底")

doc_new = """  function docIconLocation(ext) {
    try {
      const klass = __native.regGetValue(0x80000000, ext, '');
      if (!klass) return null;
      return __native.regGetValue(0x80000000, klass + '\\\\DefaultIcon', '') || null;
    } catch { return null; }
  }
"""
apps = replace_span(apps, "  function docIconLocation(ext) {", "  // 展开 %env%", doc_new + "  // 展开 %env%")

exp_new = """  function expandIconPath(p) {
    if (!p.includes('%')) return p;
    try {
      p = __native.expandEnv(p) || p;
      if (p.includes('%')) {
        const folders = { '%programfiles(x86)%': 42, '%programfiles%': 38, '%systemroot%': 36, '%windir%': 36, '%system%': 37 };
        for (const [name, csidl] of Object.entries(folders)) {
          if (!p.toLowerCase().includes(name)) continue;
          const dir = __native.folderPath(csidl);
          if (dir) p = p.replace(new RegExp(name.replace(/[()]/g, '\\\\$&'), 'gi'), dir);
        }
      }
      if (p.includes('%')) return null;
      return p;
    } catch { return null; }
  }
"""
apps = replace_span(apps, "  function expandIconPath(p) {", "  function shellIconLocation(p)", exp_new + "  function shellIconLocation(p)")

shell_wraps = """  function shellIconLocation(p) {
    return __native.shellIconLocation(p);
  }
  function shellIconPng(p, small) {
    const u8 = __native.shellIconPng(p, small);
    return u8 ? Buffer.from(u8) : null;
  }

"""
apps = replace_span(apps, "  function shellIconLocation(p)", "  async function extractIcons(apps)", shell_wraps)

old_pidl = """      if (!effTarget && info && info.pidl && info.pidl.length > 6) { // IDList-only 快捷方式：SHGetPathFromIDListW 解 PIDL
        const out = Buffer.alloc(2084);
        if (SHGetPathFromIDListW(info.pidl, out)) { const s = readW(out); if (s) effTarget = s; }
      }"""
new_pidl = """      if (!effTarget && info && info.pidl && info.pidl.length > 6) {
        const sp = __native.pidlToPath(info.pidl); if (sp) effTarget = sp;
      }"""
assert old_pidl in apps, "pidl block not found"
apps = apps.replace(old_pidl, new_pidl)

for bad in ["koffi.", "PrivateExtractIconsW(", "RegGetValueW(", "RegOpenKeyExW(", "SHGetFileInfoW("]:
    assert bad not in apps, f"leftover native call {bad}"

open(os.path.join(DST, "apps.js"), "w", encoding="utf-8", newline="\n").write(apps)

# 宿主层自带模块（覆盖 origin_main 版本）：原生助手适配层 + Win32 适配层
for name in ("helper.js", "win32.js"):
    shutil.copyfile(os.path.join(OVERRIDES, name), os.path.join(DST, name))

# 宿主端模块清单：prepare_js 对部分模块做过改写，不能直接把 origin_main 与 bin 逐字节比对；
# 记录「源文件指纹 + 产物指纹」，check.py 据此判断 bin/js/modules 是否落后于源码或产物被改动。
def _sha256(path):
    with open(path, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()

_manifest = {"outputs": {}}
_SRC_MODULES = ("config.js", "t2s.js", "system.js", "media.js", "lyrics.js", "update.js")
for _name in _SRC_MODULES:
    _src = os.path.join(SRC, _name)
    _manifest["outputs"][_name] = {
        "src": "origin_main/" + _name,
        "src_sha256": _sha256(_src),
        "out_sha256": _sha256(os.path.join(DST, _name)),
    }
_manifest["outputs"]["apps.js"] = {
    "src": "origin_main/apps.js",
    "src_sha256": _sha256(os.path.join(SRC, "apps.js")),
    "out_sha256": _sha256(os.path.join(DST, "apps.js")),
}
for _name in ("helper.js", "win32.js"):
    _src = os.path.join(OVERRIDES, _name)
    _manifest["outputs"][_name] = {
        "src": "src/script_runtime/host_app/modules/" + _name,
        "src_sha256": _sha256(_src),
        "out_sha256": _sha256(os.path.join(DST, _name)),
    }
_BUILD = os.path.join(ROOT, "build")
os.makedirs(_BUILD, exist_ok=True)
with open(os.path.join(_BUILD, "manifest-js.json"), "w", encoding="utf-8") as _f:
    json.dump(_manifest, _f, ensure_ascii=False, indent=2, sort_keys=True)

print("[prepare_js] modules written to", DST)
