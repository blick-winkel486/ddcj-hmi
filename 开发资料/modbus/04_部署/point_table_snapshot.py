#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
点表版本快照 —— 把 qt-app 里的 Modbus 点表常量导成 JSON，供版本 diff
================================================================
为什么需要
----------
点表（namespace PT，point_table.h）是屏侧和主板 GD32 之间的"协议合同"。现场最
常见的故障是"点表版本不一致"：主板固件升级后寄存器偏移/增删，屏侧还按老
地址读写 → 参数写到错误位置、状态读成乱码，而且**不报错**（Modbus 没有
"点表版本握手"）。

这个脚本把当前点表固化成一份 JSON 快照。以后每次主板方发新点表，跑一次
对比，立刻看到：
  - 哪些地址变了（改址）
  - 哪些寄存器新增 / 删除了
  - 哪些只是改了注释（不影响协议，可忽略）

用法
----
    # 生成快照
    python3 point_table_snapshot.py --dump point_table_v1.1.json

    # 对比两份快照（新 vs 旧），只列差异
    python3 point_table_snapshot.py --diff point_table_v1.2.json point_table_v1.1.json

    # 直接对 point_table.h 生成快照到 stdout（调试）
    python3 point_table_snapshot.py --backend ../qt-app/src/backend/point_table.h --stdout

零依赖：只用标准库。point_table.h 路径默认按仓库相对位置找（2026-11-02 从 backend.h 迁出）。
"""

import argparse
import json
import re
import sys
try:
    sys.stdout.reconfigure(encoding="utf-8")  # Windows 控制台默认 GBK，dBμV 之类会崩
except Exception:
    pass
import os

DEFAULT_BACKEND = os.path.join(
    os.path.dirname(os.path.abspath(__file__)),
    "..", "..", "..", "qt-app", "src", "backend", "point_table.h")


def parse_point_table(path):
    """解析 namespace PT { ... } 里的 constexpr 常量。

    返回 list[dict]：每个 {name, addr, comment, kind}。
    kind: reg(寄存器) / coil(线圈) / size(区长度，非地址)。
    """
    src = open(path, encoding="utf-8").read()
    # 只取 namespace PT { ... } 这一段（第一个 namespace PT 到对应闭括号）
    m = re.search(r"namespace PT \{(.*?)\n\} // namespace PT", src, re.S)
    if not m:
        raise ValueError("在 %s 里找不到 namespace PT { ... }" % path)
    body = m.group(1)

    items = []
    # 匹配 constexpr int NAME = 0x....;  // 注释
    # 同一行可能有两个常量（constexpr int A = 0x..; constexpr int B = 0x..;）
    line_re = re.compile(r"constexpr int (\w+)\s*=\s*(0x[0-9A-Fa-f]+|\d+)\s*;?\s*(//.*)?")
    for ln in body.splitlines():
        for m2 in line_re.finditer(ln):
            name = m2.group(1)
            addr = int(m2.group(2), 16 if m2.group(2).startswith("0x") else 10)
            comment = (m2.group(3) or "").strip().lstrip("/").strip()
            items.append({
                "name": name,
                "addr": addr,
                "hex": "0x%04X" % addr,
                "comment": comment,
            })
    return items


def classify(items):
    """给每个常量打 kind：reg(寄存器) / coil(线圈) / size(区长度)。

    ★ 线圈和寄存器是两个独立命名空间，不能按地址数值区分（寄存器 0x0001~0x000F
      会和线圈 1~15 撞值）。线圈靠命名前缀 COIL_ 识别；区长度靠 _TOTAL 后缀。
    """
    out = []
    for it in items:
        if it["name"].endswith("_TOTAL"):
            kind = "size"
        elif it["name"].startswith("COIL_"):
            kind = "coil"
        else:
            kind = "reg"
        it["kind"] = kind
        out.append(it)
    return out


def dump(path, as_json=False):
    items = classify(parse_point_table(path))
    snapshot = {
        "source": path,
        "schema": 1,
        "points": items,
        "count": len(items),
    }
    return snapshot


def fmt_addr(it):
    return it["hex"] if it["kind"] != "size" else "(%d 字)" % it["addr"]


def diff(new_path, old_path):
    new = {it["name"]: it for it in classify(parse_point_table(new_path))}
    old = {it["name"]: it for it in classify(parse_point_table(old_path))}

    lines = []
    added = [n for n in new if n not in old]
    removed = [n for n in old if n not in new]
    changed = [n for n in new if n in old and new[n]["addr"] != old[n]["addr"]]
    comment_only = [n for n in new if n in old and new[n]["addr"] == old[n]["addr"]
                    and new[n]["comment"] != old[n]["comment"]]

    lines.append("## 点表差异（%s → %s）" % (
        os.path.basename(old_path), os.path.basename(new_path)))
    lines.append("")

    if not (added or removed or changed):
        lines.append("✅ 无地址级差异。" + ("（仅注释有变，见下）" if comment_only else ""))
    else:
        if added:
            lines.append("### 新增（%d）" % len(added))
            for n in sorted(added, key=lambda x: new[x]["addr"]):
                it = new[n]
                lines.append("- `%s` = %s  %s" % (n, fmt_addr(it), it["comment"]))
            lines.append("")
        if removed:
            lines.append("### 删除（%d）" % len(removed))
            for n in sorted(removed, key=lambda x: old[x]["addr"]):
                it = old[n]
                lines.append("- `%s` 曾是 %s  %s" % (n, fmt_addr(it), it["comment"]))
            lines.append("")
        if changed:
            lines.append("### ⚠ 改址（%d）—— 这些会导致读写错位，必须重新对齐" % len(changed))
            for n in sorted(changed, key=lambda x: new[x]["addr"]):
                lines.append("- `%s`：%s → %s" % (n, fmt_addr(old[n]), fmt_addr(new[n])))
            lines.append("")

    if comment_only:
        lines.append("### 仅注释变化（%d，不影响协议）" % len(comment_only))
        for n in sorted(comment_only):
            lines.append("- `%s`（%s）：%s → %s" % (
                n, fmt_addr(new[n]), old[n]["comment"], new[n]["comment"]))
        lines.append("")

    if changed:
        lines.append("> 改址是最危险的：Modbus 不报错，屏会往错误地址读写，")
        lines.append("> 表现为参数写不进去 / 状态读成乱码，且极难排查。")
        lines.append("> 出现改址，先核对主板固件版本，再决定要不要更新屏侧点表。")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description="点表版本快照 / 对比")
    ap.add_argument("--backend", default=DEFAULT_BACKEND, help="point_table.h 路径")
    ap.add_argument("--dump", metavar="FILE.json", help="把当前点表存成 JSON 快照")
    ap.add_argument("--diff", nargs=2, metavar=("NEW.json", "OLD.json"),
                    help="对比两份快照，只列差异")
    ap.add_argument("--stdout", action="store_true", help="快照打到 stdout（调试）")
    args = ap.parse_args()

    if args.diff:
        new_f, old_f = args.diff
        # 支持直接给 point_table.h 路径，也支持给快照 JSON
        new_items = _load(new_f, args.backend)
        old_items = _load(old_f, args.backend)
        print(diff_by_items(new_items, old_items, new_f, old_f))
        return 0

    snap = dump(args.backend)
    if args.dump:
        with open(args.dump, "w", encoding="utf-8") as f:
            json.dump(snap, f, ensure_ascii=False, indent=2)
        print("已写快照：%s（%d 个常量）" % (args.dump, snap["count"]))
    if args.stdout or not args.dump:
        print(json.dumps(snap, ensure_ascii=False, indent=2))
    return 0


def _load(path, backend_default):
    """快照文件或 backend.h 都可以喂进来。"""
    if path.endswith(".json"):
        with open(path, encoding="utf-8") as f:
            return f.read()
    # 否则当 point_table.h 解析
    snap = dump(path)
    return json.dumps(snap, ensure_ascii=False, indent=2)


def diff_by_items(new_json, old_json, new_name, old_name):
    new_snap = json.loads(new_json)
    old_snap = json.loads(old_json)
    new = {it["name"]: it for it in new_snap["points"]}
    old = {it["name"]: it for it in old_snap["points"]}
    lines = ["## 点表差异（%s → %s）" % (os.path.basename(old_name), os.path.basename(new_name)), ""]
    added = [n for n in new if n not in old]
    removed = [n for n in old if n not in new]
    changed = [n for n in new if n in old and new[n]["addr"] != old[n]["addr"]]
    if not (added or removed or changed):
        lines.append("✅ 无地址级差异。")
    if added:
        lines.append("### 新增（%d）" % len(added))
        for n in sorted(added, key=lambda x: new[x]["addr"]):
            lines.append("- `%s` = %s  %s" % (n, new[n]["hex"], new[n]["comment"]))
        lines.append("")
    if removed:
        lines.append("### 删除（%d）" % len(removed))
        for n in sorted(removed, key=lambda x: old[x]["addr"]):
            lines.append("- `%s` 曾是 %s  %s" % (n, old[n]["hex"], old[n]["comment"]))
        lines.append("")
    if changed:
        lines.append("### ⚠ 改址（%d）—— 读写会错位" % len(changed))
        for n in sorted(changed, key=lambda x: new[x]["addr"]):
            lines.append("- `%s`：%s → %s" % (n, old[n]["hex"], new[n]["hex"]))
        lines.append("")
        lines.append("> 改址最危险：Modbus 不报错，屏往错误地址读写，表现为参数写不进去/状态乱码。")
    return "\n".join(lines)


if __name__ == "__main__":
    sys.exit(main())
