# -*- coding: utf-8 -*-
"""棘轮检查：现行目录不得新增「变更记录」章节。

法则来源：AGENTS.md §3 规则 4「正文只写现行值，不堆积变更注」。
历史变更只在 decisions/（D/X/P）与 history/（G 编号）留权威记录，并双向链接；
reference/how-to/explanation/status 属于现行知识，不该有 `## 变更记录` 区。

模式 = ratchet（棘轮）：存量在 BASELINE 里的豁免、不阻断；
新增基线之外的变更记录章节 → exit 1 阻断。这样既不清算历史，又防止继续堆积。

用法（仓库根）：python docs/tools/scripts/check_changelog.py
"""
import re
import sys
from pathlib import Path

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

ROOT = Path(__file__).resolve().parents[3]
SCAN_DIRS = ("docs/reference", "docs/how-to", "docs/explanation", "docs/status")
SECTION_RE = re.compile(r"^##\s+.*变更记录", re.M)
STRIKE_RE = re.compile(r"~~.+?~~")

# 存量豁免：已人工 review、内容有保留价值的变更记录章节（改一处需在此登记）。
# M2 §六 记 CAM_MCLK 78→108 脚踩坑（无 pinctrl 会 detection failed），属规则 4
# 允许的「会让人重蹈覆辙的已否结论」，待迁 explanation/经验/ 后再从此处移除。
BASELINE = {
    ("docs/reference/模块/M2_核心板.md", "## 六、变更记录"),
}

violations = []
strike_total = 0
scanned = 0
for d in SCAN_DIRS:
    for p in sorted((ROOT / d).rglob("*.md")):
        scanned += 1
        rel = p.relative_to(ROOT).as_posix()
        text = p.read_text(encoding="utf-8", errors="replace")
        for m in SECTION_RE.finditer(text):
            title = m.group(0).strip()
            if (rel, title) not in BASELINE:
                line_no = text[:m.start()].count("\n") + 1
                violations.append((rel, line_no, title))
        strike_total += len(STRIKE_RE.findall(text))

print(f"scanned {scanned} markdown files in {', '.join(SCAN_DIRS)}")
print(f"[info] 现行目录 ~~删除线~~ 更正注存量 {strike_total} 处（不阻断，逐条 review 后再迁 decisions/经验/）")
if violations:
    print(f"VIOLATION: {len(violations)} 处新增变更记录章节（基线之外）：")
    for rel, line_no, title in violations:
        print(f"  {rel}:{line_no}  {title}")
    print("→ 正文只写现行值；变更移 decisions/ 或 history/，或登记到本脚本 BASELINE")
    sys.exit(1)
print(f"OK: 无新增变更记录章节（存量豁免 {len(BASELINE)} 处）")
