# -*- coding: utf-8 -*-
"""校验 docs/README.md 声称的文档篇数与磁盘实际一致。

法则来源：AGENTS.md §3.6 / docs/README.md §三「索引跟着改，计数跟磁盘一致」。
历史上 docs/README.md 写死「共 77 篇」，文档增删后必然过期。

用法（仓库根）：python docs/tools/scripts/check_doc_index.py
退出码 0 = 一致。
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
readme = ROOT / "docs" / "README.md"
text = readme.read_text(encoding="utf-8", errors="replace")

# 匹配「共 **77 篇**」这类写法
m = re.search(r"共\s*\*\*(\d+)\s*篇\*\*", text)
if not m:
    print("WARN: docs/README.md 未找到篇数声明，无法校验；建议写「共 **N 篇**」格式")
    sys.exit(0)

claimed = int(m.group(1))
actual = len(list((ROOT / "docs").rglob("*.md")))
print(f"docs/README.md claims {claimed} 篇；磁盘实际 {actual} 篇")
if claimed != actual:
    print(f"MISMATCH: 篇数不一致（差 {actual - claimed}）")
    print("→ 更新 docs/README.md 的篇数，篇数以磁盘为准")
    sys.exit(1)
print("OK: 篇数一致")
