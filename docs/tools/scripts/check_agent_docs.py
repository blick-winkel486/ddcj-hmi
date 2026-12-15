# -*- coding: utf-8 -*-
"""机械强制「入口文件只做指针」：禁止在工具入口里复述硬约束数值。

法则来源：AGENTS.md §7「各工具入口只做指针，不复制正文」。
历史上这里的复制体腐烂过：.cursor/rules/project.mdc 与 .clinerules（2026-10-21）
写成 `U25 = +24V`，而权威源 docs/reference/关键事实与口径.md 是 `U7 = +12V_IN`。

用法（仓库根）：python docs/tools/scripts/check_agent_docs.py
退出码 0 = 全部入口合规。
"""
import re
import sys
from pathlib import Path

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

ROOT = Path(__file__).resolve().parents[3]

# 只有这些文件被允许写硬约束数值（权威源）。
AUTHORITY = ("docs/reference/关键事实与口径.md",)

# 会被 agent 自动读入的入口文件。
ENTRYPOINTS = (
    "CLAUDE.md",
    ".cursor/rules/project.mdc",
    ".clinerules",
    ".github/copilot-instructions.md",
)

# 硬约束数值/事实的指纹：只允许出现在权威源。
# 界面尺寸、供电、接口位号、温宽、板框、接插件型号等。
FORBIDDEN = (
    r"220\s*[×x]\s*165",
    r"238\s*[×x]\s*185\s*[×x]\s*60",
    r"\b96\s*[×x]\s*156\b",
    r"\+?24\s*V\b",
    r"\+?12\s*V\b",
    r"\bU25\b",
    r"\bU7\b",
    r"−20\s*~|-\s*20\s*~",
    r"PH2\.0",
    r"1500000",
)

patterns = [re.compile(p, re.IGNORECASE) for p in FORBIDDEN]

authority_text = ""
for rel in AUTHORITY:
    p = ROOT / rel
    if p.exists():
        authority_text += p.read_text(encoding="utf-8", errors="replace")

# 用权威源自身做自检：若权威源里都不存在的指纹，说明规则已过期，报错让人更新脚本。
missing_in_authority = [p.pattern for p in patterns if not p.search(authority_text)]
# 供电/接口指纹在权威源里写法特殊（+12V_IN、24V 历史说明），逐个宽松匹配。
# 这里只做提醒，不阻断：真正的阻断看入口文件命中。
if missing_in_authority:
    print(f"[warn] 指纹未在权威源命中（可能已过期，请复核脚本）：{missing_in_authority}")

violations = []
for rel in ENTRYPOINTS:
    p = ROOT / rel
    if not p.exists():
        print(f"[skip] 不存在：{rel}")
        continue
    text = p.read_text(encoding="utf-8", errors="replace")
    # 去掉代码块与 frontmatter 不参与（入口文件里通常没有硬约束代码块）
    for pat in patterns:
        m = pat.search(text)
        if m:
            line_no = text[:m.start()].count("\n") + 1
            snippet = text.splitlines()[line_no - 1].strip()[:100]
            violations.append((rel, line_no, pat.pattern, snippet))

print(f"checked {len(ENTRYPOINTS)} entrypoints against {len(patterns)} authority fingerprints")
if violations:
    print(f"VIOLATION: {len(violations)} 处硬约束数值复述在入口文件中：")
    for rel, line_no, pat, snippet in violations:
        print(f"  {rel}:{line_no}  [{pat}]  {snippet}")
    print("→ 删除入口里的数值，改为指向 docs/reference/关键事实与口径.md")
    sys.exit(1)
print("OK: 入口文件均未复述硬约束数值")
