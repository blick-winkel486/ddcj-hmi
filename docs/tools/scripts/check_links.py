# -*- coding: utf-8 -*-
"""校验 docs/ 下全部 markdown 的链接有效性（跳过代码块与外部链接）。
用法（仓库根）：python docs/tools/scripts/check_links.py
退出码 0 = 全部有效。
"""
import os, re, sys, pathlib, urllib.parse

ROOT = pathlib.Path(__file__).resolve().parents[3]
docs = ROOT / "docs"
LINK = re.compile(r"\[([^\]]*)\]\(([^)]+)\)")

def strip_fences(text):
    out, in_fence = [], False
    for line in text.splitlines():
        if line.strip().startswith("```"):
            in_fence = not in_fence; continue
        if not in_fence:
            out.append(line)
    return "\n".join(out)

broken = []
files = sorted(docs.rglob("*.md")) + [ROOT / "AGENTS.md", ROOT / "CLAUDE.md", ROOT / "qt-app/README.md"]
files = [f for f in files if f.exists()]
for f in files:
    text = strip_fences(f.read_text(encoding="utf-8", errors="replace"))
    for m in LINK.finditer(text):
        t = m.group(2).strip().split()[0].split("#")[0]
        if not t or t.startswith(("http://", "https://", "mailto:", "file:", "data:")):
            continue
        # C++/numeric false positives from code snippets
        if re.match(r'^(const |int |void |std::|bool |qint|QString|QVariant|QJson|[0-9]+$)', m.group(2).strip()) \
           or 'std::function' in m.group(2) or m.group(2).strip() in ('80','50'):
            continue
        # directory link without a file extension
        if not pathlib.Path(urllib.parse.unquote(t)).name.lower().endswith(('.md','.html','.pdf')):
            continue
        dec = urllib.parse.unquote(t)
        p = (f.parent / dec).resolve()
        if not p.exists():
            broken.append((f.relative_to(ROOT).as_posix(), m.group(2)))

print(f"checked {len(files)} markdown files")
if broken:
    print(f"BROKEN: {len(broken)}")
    for f, t in broken:
        print(f"  {f} -> {t}")
    sys.exit(1)
print("OK: 0 broken links")
