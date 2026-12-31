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
