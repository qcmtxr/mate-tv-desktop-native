#!/usr/bin/env python3
"""Zero-dependency project checks: JS/Python syntax, renderer sync, HTML ids, BOM, evals untouched."""
import ast
import hashlib
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
errors = []

# 1. Python syntax (strict UTF-8 catches BOM)
for p in sorted(list((ROOT / "scripts").glob("*.py")) + list((ROOT / "evals").glob("*.py"))):
    try:
        ast.parse(p.read_text(encoding="utf-8"), filename=str(p))
    except Exception as e:
        errors.append(f"python syntax {p.relative_to(ROOT)}: {e}")

# 2. JS syntax via node --check
node = shutil.which("node")
if not node:
    errors.append("node not found")
else:
    js_files = sorted(
        list((ROOT / "renderer" / "js").glob("*.js"))
        + list((ROOT / "origin_main").glob("*.js"))
        + [ROOT / "src/script_runtime/host_app/main_host.js", ROOT / "src/bridge/web/bridge.js"]
    )
    for p in js_files:
        r = subprocess.run([node, "--check", str(p)], capture_output=True, text=True)
        if r.returncode != 0:
            errors.append(f"js syntax {p.relative_to(ROOT)}: {r.stderr.strip()}")

# 3. BOM check (PowerShell files may keep BOM for PS 5.1 compatibility)
for p in list((ROOT / "renderer").rglob("*.js")) + list((ROOT / "renderer").rglob("*.html")) + list((ROOT / "scripts").glob("*.py")):
    if p.read_bytes().startswith(b"\xef\xbb\xbf"):
        errors.append(f"UTF-8 BOM: {p.relative_to(ROOT)}")

# 4. HTML duplicate ids
html = (ROOT / "renderer/index.html").read_text(encoding="utf-8")
ids = re.findall(r'\bid="([^"]+)"', html)
dups = sorted({x for x in ids if ids.count(x) > 1})
if dups:
    errors.append(f"duplicate HTML ids: {dups}")

# 5. Sync: renderer -> bin/renderer, and source JS -> staged bin copies
def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

for p in sorted((ROOT / "renderer").rglob("*")):
    if not p.is_file():
        continue
    q = ROOT / "bin" / "renderer" / p.relative_to(ROOT / "renderer")
    if not q.exists():
        errors.append(f"not staged: {q.relative_to(ROOT)}")
    elif digest(p) != digest(q):
        errors.append(f"out of sync: {q.relative_to(ROOT)}")
for src, dst in (
    ("src/script_runtime/host_app/main_host.js", "bin/js/main_host.js"),
    ("src/bridge/web/bridge.js", "bin/js/bridge.js"),
    ("origin_main/config.js", "bin/js/modules/config.js"),
):
    a, b = ROOT / src, ROOT / dst
    if not b.exists() or digest(a) != digest(b):
        errors.append(f"out of sync: {dst}")

# 5.1 构建指纹：宿主模块（origin_main → bin/js/modules 有改写，用清单比对）与 C++ 二进制
def _sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

mj = ROOT / "build" / "manifest-js.json"
if not mj.exists():
    errors.append("missing build/manifest-js.json（请运行 scripts/build.py）")
else:
    man = json.loads(mj.read_text(encoding="utf-8"))
    for out_name, ent in sorted(man.get("outputs", {}).items()):
        src = ROOT / ent["src"]
        out = ROOT / "bin" / "js" / "modules" / out_name
        if not src.exists():
            errors.append(f"js manifest src missing: {ent['src']}")
        elif _sha(src) != ent.get("src_sha256"):
            errors.append(f"js module stale: {ent['src']} changed since last build")
        if not out.exists():
            errors.append(f"missing staged module: bin/js/modules/{out_name}")
        elif _sha(out) != ent.get("out_sha256"):
            errors.append(f"staged module out of date: bin/js/modules/{out_name}")

mb = ROOT / "build" / "manifest-bin.json"
if not mb.exists():
    errors.append("missing build/manifest-bin.json（请运行 scripts/build.py）")
else:
    man = json.loads(mb.read_text(encoding="utf-8"))
    for rel, want in sorted(man.get("sources", {}).items()):
        src = ROOT / rel
        if not src.exists():
            errors.append(f"binary source missing: {rel}")
        elif _sha(src) != want:
            errors.append(f"binary stale: {rel} changed since last build")
    for rel, want in sorted(man.get("outputs", {}).items()):
        f = ROOT / rel
        if not f.exists():
            errors.append(f"missing binary: {rel}")
        elif _sha(f) != want:
            errors.append(f"binary modified since build: {rel}")

# 5.2 渲染层模块悬空引用：createX(deps) 工厂模块拆出后，调用点若仍裸引用搬走的函数，只在执行到该路径时才抛
#      ReferenceError（node --check 只查语法；2026-01-01 openMusicHome 就是这样漏进去的，右键音乐卡整张菜单打不开）。
#      启发式：模块工厂作用域（缩进 2 空格）声明的名字被导入方裸引用、且导入方没有任何同名声明 → 悬空；
#              反向同理（导入方顶层声明被模块裸引用、模块未声明 / 未解构进 deps / 未 import）。
_IDENT = re.compile(r"(?<![\w$./])([A-Za-z_$][\w$]*)(?![\w$])(?!\s*:(?!:))")
_FACTORY_DECL = re.compile(r"^  (?:async\s+)?function\s+\*?\s*([A-Za-z_$][\w$]*)|^  (?:const|let|var)\s+([A-Za-z_$][\w$]*)", re.M)
_TOP_DECL = re.compile(r"^(?:async\s+)?function\s+\*?\s*([A-Za-z_$][\w$]*)|^(?:const|let|var)\s+([A-Za-z_$][\w$]*)"
                       r"|^(?:const|let|var)\s*\{([^}]*)\}", re.M)
_ANY_DECL = re.compile(r"\b(?:async\s+)?function\s*\*?\s*([A-Za-z_$][\w$]*)|\b(?:const|let|var)\s+([A-Za-z_$][\w$]*)"
                       r"|\b(?:const|let|var)\s*\{([^}]*)\}|\bfunction\s*[\w$]*\s*\(([^()]*)\)"
                       r"|\(([^()]*)\)\s*=>|\bcatch\s*\(([^()]*)\)")
_IMPORT_DECL = re.compile(r"import\s*\{([^}]*)\}\s*from")

def _pattern_names(group):
    out = set()
    for part in re.split(r"[,{\[\]]", group):
        part = re.split(r"[:=]", part, 1)[0].strip()
        if re.fullmatch(r"[A-Za-z_$][\w$]*", part):
            out.add(part)
    return out

def _declared(text, scope):
    names = set()
    for m in (_FACTORY_DECL if scope == "factory" else _TOP_DECL if scope == "top" else _ANY_DECL).finditer(text):
        for g in m.groups():
            if g:
                names |= _pattern_names(g)
    if scope != "factory":
        for m in _IMPORT_DECL.finditer(text):
            names |= {p.split(" as ")[-1].strip() for p in m.group(1).split(",") if p.strip()}
    return names

def _bare_refs(text):
    code = re.sub(r"//.*$", "", text, flags=re.M)
    code = re.sub(r"`[^`]*`", "``", code)
    code = re.sub(r"'[^']*'|\"[^\"]*\"", "''", code)
    out = {}
    for i, line in enumerate(code.split("\n"), 1):
        for m in _IDENT.finditer(line):
            out.setdefault(m.group(1), []).append(i)
    return out

def dangling_refs(js_dir):
    files = {p.name: p.read_text(encoding="utf-8") for p in sorted(js_dir.glob("*.js"))}
    bad = []
    for mod, mtext in files.items():
        for fac in re.findall(r"^export function (create\w+)\(", mtext, re.M):
            m_fac, m_all, m_refs = _declared(mtext, "factory"), _declared(mtext, "any"), _bare_refs(mtext)
            for pname, ptext in files.items():
                if pname == mod or not re.search(r"import\s*\{\s*" + fac + r"\s*\}\s*from", ptext):
                    continue
                p_top, p_all, p_refs = _declared(ptext, "top"), _declared(ptext, "any"), _bare_refs(ptext)
                for n in sorted(m_fac - p_all):
                    if n in p_refs:
                        bad.append(f"dangling ref: {pname}:{p_refs[n][0]} 裸引用 {mod} 的 {n}（应经 {fac}() 返回对象取）")
                for n in sorted(p_top - m_all):
                    if n in m_refs:
                        bad.append(f"dangling ref: {mod}:{m_refs[n][0]} 裸引用 {pname} 的 {n}（应加进 deps 解构）")
    return bad

for e in dangling_refs(ROOT / "renderer" / "js"):
    errors.append(e)

# 6. evals/ must stay untouched
if (ROOT / ".git").exists():
    r = subprocess.run(["git", "status", "--porcelain", "--", "evals"], cwd=ROOT, capture_output=True, text=True)
    if r.stdout.strip():
        errors.append("evals/ modified:\n" + r.stdout.strip())

if errors:
    print("CHECK FAILED")
    for e in errors:
        print(" -", e)
    sys.exit(1)
print("CHECK OK")
