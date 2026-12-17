# -*- coding: utf-8 -*-
"""机械扫描现行文档中的「已失效结论」，防止状态源再次腐烂。

法则来源：AGENTS.md §3.4（正文只写现行值、不留更正注）/ §3.5（单一状态源）。
背景：2026-12-14 真板实测推翻了「双路 IPC 接不进真板」「以太网只剩主板 P4」等
旧结论，但这些旧表述散落在 6 份现行文档里没清干净，误导了后续接手的 AI。

规则源：docs/tools/stale_facts.json（每条旧结论的特征串 + 现行值 + 权威链接）。
扫描现行四目录；docs/history 冻结快照不在扫描范围，天然豁免。
存量「复述历史/带时间限定」的行登记在 exempt_baseline（棘轮，仿 check_changelog.py）：
新出现的旧结论一律阻断，不会因历史回顾误报。

用法（仓库根）：python docs/tools/scripts/check_stale_facts.py
退出码 0 = 现行目录无失效陈述。
"""
import json
import re
import sys
from pathlib import Path

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

ROOT = Path(__file__).resolve().parents[3]
RULES = ROOT / "docs" / "tools" / "stale_facts.json"
SCAN_DIRS = ("docs/status", "docs/reference", "docs/explanation", "docs/guides")

data = json.loads(RULES.read_text(encoding="utf-8"))
patterns = [(r["id"], re.compile(r["regex"]), r["现行值"], r["权威"]) for r in data["patterns"]]
exempt = data.get("exempt_baseline", [])


def is_exempt(rel, line):
    for e in exempt:
        if e["file"] == rel and e["contains"] in line:
            return True
    return False


violations = []
scanned = 0
exempt_hits = 0
for d in SCAN_DIRS:
    base = ROOT / d
    if not base.exists():
        continue
    for p in sorted(base.rglob("*.md")):
        scanned += 1
        rel = p.relative_to(ROOT).as_posix()
        for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            for fid, pat, current, authority in patterns:
                if not pat.search(line):
                    continue
                if is_exempt(rel, line):
                    exempt_hits += 1
                    continue
                snippet = line.strip()[:110]
                violations.append((rel, lineno, fid, snippet, current, authority))

print(f"scanned {scanned} md files in {', '.join(SCAN_DIRS)} against {len(patterns)} stale-fact patterns")
print(f"[info] {exempt_hits} 处命中落在 exempt_baseline（复述历史的合法引用，豁免）")
if violations:
    print(f"VIOLATION: {len(violations)} 处已失效结论残留在现行文档：")
    for rel, lineno, fid, snippet, current, authority in violations:
        print(f"  [{fid}] {rel}:{lineno}")
        print(f"      命中：{snippet}")
        print(f"      现行值：{current}")
        print(f"      权威：{authority}")
    print("→ 按现行值改写正文（不要写更正注）；确需复述历史的，在 stale_facts.json 的 exempt_baseline 登记")
    sys.exit(1)
print("OK: 现行目录无失效陈述")
