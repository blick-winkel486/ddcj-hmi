#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
生成《位号总表》—— 从嘉立创 EDA 实时导出，不手工维护。

用法（在 docs/99_构建脚本 目录下）：
    python gen_ledger.py                 # 用默认会话
    python gen_ledger.py --session <id>  # 指定 EDA 会话
    python gen_ledger.py --out <路径>    # 指定输出文件

原理：原理图是唯一事实来源。本脚本每次重新拉一遍，覆盖写入 MD。
      所以表里的内容永远等于图上现状，不存在"忘了更新"。
"""
import argparse
import json
import os
import re
import subprocess
import sys
from datetime import datetime

INVOKE = r"D:/AI-agent/AI_skill/tools/easyeda-cli/invoke.py"
# 会话 id 每次重启 EDA 都会变，不硬编码。留空 = 让 invoke.py 自动挑一个 alive 的会话。
# 需要钉住某个会话时：python gen_ledger.py --session <id> 或设环境变量 EDA_SESSION。
DEFAULT_SESSION = ""
HERE = os.path.dirname(os.path.abspath(__file__))
JS = os.path.join(HERE, "_gen_ledger.js")
OUT = os.path.join(HERE, "..", "reference", "位号总表.md")

# 位号前缀 → 类别（只影响分节标题，不影响数据）
CATS = {
    "C": "电容", "R": "电阻", "D": "二极管 / TVS", "Q": "三极管 / MOS",
    "U": "IC", "J": "连接器 / 排针", "L": "电感", "FB": "磁珠",
    "F": "保险丝 / PTC", "SW": "按键 / 开关", "Y": "晶振", "X": "晶振",
    "LED": "发光二极管", "TP": "测试点", "CN": "连接器", "P": "排针",
    "RS": "采样电阻", "BT": "电池", "MK": "安装孔", "T": "变压器",
}


def run_js(session):
    cmd = [sys.executable, INVOKE, "run", JS]
    if session:
        cmd += ["--session", session]
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                       errors="replace", cwd=HERE, timeout=180)
    out = (p.stdout or "") + "\n" + (p.stderr or "")
    m = re.search(r"Stdout:\s*(.*?)\nStderr:", out, re.S)
    payload = m.group(1).strip() if m else out.strip()
    obj = json.loads(payload)
    if not obj.get("ok"):
        raise SystemExit("EDA 调用失败：%s" % json.dumps(obj.get("error"), ensure_ascii=False))
    val = obj["value"]
    return json.loads(val) if isinstance(val, str) else val


def split_desig(d):
    m = re.match(r"^([A-Za-z]+)(\d+)$", d)
    if m:
        return m.group(1).upper(), int(m.group(2))
    return d, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--session", default=os.environ.get("EDA_SESSION", DEFAULT_SESSION))
    ap.add_argument("--out", default=OUT)
    a = ap.parse_args()

    data = run_js(a.session)
    rows = data.get("rows") or []
    if not rows:
        raise SystemExit("没读到器件，检查 EDA 是否打开")

    groups = {}
    for r in rows:
        pre, num = split_desig(r["d"])
        r["_pre"] = pre
        r["_num"] = num
        groups.setdefault(pre, []).append(r)
    for k in groups:
        groups[k].sort(key=lambda r: (r["_num"] if r["_num"] is not None else 1 << 30, r["d"]))

    L = []
    L.append("# 位号总表（自动生成，勿手工编辑）")
    L.append("")
    L.append("> **原理图是唯一事实来源。** 本文件由 `docs/99_构建脚本/gen_ledger.py` 一次性拉取 EDA 现状生成，")
    L.append("> 覆盖写入。**不要在这里手改** —— 手改的表会和图上不一致，而且不会报错，")
    L.append("> 上一版就是因为凭记忆编号，才撞了 `D1/D2/C25` 三个已占用的位号。")
    L.append("")
    L.append("```bash")
    L.append("cd docs/99_构建脚本")
    L.append("python gen_ledger.py            # 重新生成")
    L.append("```")
    L.append("")
    L.append("| 项 | 值 |")
    L.append("|---|---|")
    L.append("| 生成时间 | %s |" % datetime.now().strftime("%Y-%m-%d %H:%M:%S"))
    L.append("| 器件总数 | **%d** |" % data.get("total", len(rows)))
    L.append("| 前缀种类 | %d |" % len(groups))
    L.append("")
    L.append("> **口径说明**：`sch_PrimitiveComponent.getAll()` 返回的对象数比本表多（曾出现 168 对 105），")
    L.append("> 差值是 **`netflag/GND` 电源符号 35 个 + `short_symbol` 短接符号 28 个** —— 它们没有位号、")
    L.append("> 不进 BOM、不算器件。**本表只统计有位号的真实器件**，所以才是准的那份。")
    L.append("")
    L.append("---")
    L.append("")
    L.append("## 1. 位号占用一览（找下一个可用号看这里）")
    L.append("")
    L.append("| 前缀 | 类别 | 已用个数 | 最大号 | 中间空缺 | **下一个可用** |")
    L.append("|---|---|---|---|---|---|")
    for pre in sorted(groups, key=lambda k: (-len(groups[k]), k)):
        nums = [r["_num"] for r in groups[pre] if r["_num"] is not None]
        cat = CATS.get(pre, "—")
        if not nums:
            L.append("| `%s` | %s | %d | — | — | 自行指定 |" % (pre, cat, len(groups[pre])))
            continue
        mx = max(nums)
        used = set(nums)
        gaps = [i for i in range(1, mx + 1) if i not in used]
        gaps_txt = "、".join(str(g) for g in gaps[:12]) + ("…" if len(gaps) > 12 else "") if gaps else "无"
        L.append("| `%s` | %s | %d | %d | %s | **%s%d** |" % (pre, cat, len(nums), mx, gaps_txt, pre, mx + 1))
    L.append("")
    L.append("---")
    L.append("")
    L.append("## 2. 全部器件")
    L.append("")
    for pre in sorted(groups, key=lambda k: (-len(groups[k]), k)):
        cat = CATS.get(pre, "其他")
        L.append("### %s · %s（%d）" % (pre, cat, len(groups[pre])))
        L.append("")
        L.append("| 位号 | 名称 / 值 | LCSC 品名 | LCSC | 封装 | 厂商 | X | Y |")
        L.append("|---|---|---|---|---|---|---|---|")
        for r in groups[pre]:
            L.append("| **%s** | %s | %s | %s | %s | %s | %s | %s |" % (
                r["d"],
                r.get("name") or "—",
                r.get("part") or "—",
                r.get("lcsc") or "—",
                r.get("fp") or "—",
                (r.get("mfr") or "—")[:18],
                r.get("x") if r.get("x") is not None else "—",
                r.get("y") if r.get("y") is not None else "—",
            ))
        L.append("")
    L.append("---")
    L.append("")
    L.append("## 3. 按名称汇总（同值器件集中看，便于合并采购）")
    L.append("")
    names = {}
    for r in rows:
        n = (r.get("name") or "").strip()
        if n:
            names.setdefault(n, []).append(r["d"])
    L.append("| 名称 / 值 | 个数 | 位号 |")
    L.append("|---|---|---|")
    for n in sorted(names, key=lambda k: (-len(names[k]), k)):
        ds = names[n]
        L.append("| `%s` | %d | %s |" % (n, len(ds), "、".join(ds[:14]) + ("…" if len(ds) > 14 else "")))
    L.append("")

    path = os.path.abspath(a.out)
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(L) + "\n")
    print("已生成：%s" % path)
    print("器件 %d 件，前缀 %d 类" % (data.get("total", len(rows)), len(groups)))
    for pre in sorted(groups, key=lambda k: -len(groups[k]))[:6]:
        nums = [r["_num"] for r in groups[pre] if r["_num"] is not None]
        if nums:
            print("  %-4s 已用 %2d，最大 %d → 下一个 %s%d" % (pre, len(nums), max(nums), pre, max(nums) + 1))


if __name__ == "__main__":
    main()
