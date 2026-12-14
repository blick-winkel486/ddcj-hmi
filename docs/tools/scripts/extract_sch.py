#!/usr/bin/env python3
# 从 Altium/Protel SchDoc 二进制里抽取明文 RECORD 记录，列出元件清单与网络标签
import sys, re

F = sys.argv[1] if len(sys.argv) > 1 else r"D:\it\实习\电卫士\原始资料\DDCJ-CPU_V102(飞线后的图).SchDoc"
data = open(F, "rb").read()

# 找到所有 |RECORD=N|...| 片段（记录以 RECORD= 分隔）
txt = data.decode("latin-1", "ignore")
# 拆分记录
parts = re.split(r'\|RECORD=', txt)
records = []
for p in parts[1:]:
    body = p
    m = re.match(r'(\d+)\|(.*)', body, re.S)
    if not m:
        continue
    rid = int(m.group(1))
    body = m.group(2)
    kv = {}
    for k, v in re.findall(r'([A-Za-z0-9_%]+)=([^|]*)', body):
        kv[k] = v.strip()
    records.append((rid, kv))

# 组装元件：RECORD=1 为元件头，后续 RECORD=34(位号)/RECORD=41(注释/参数) 跟随
components = []          # (designator, libref, comment, params)
cur_lib = None
desig = None; comment = None; params = {}
for rid, kv in records:
    if rid == 1:
        # 新元件
        if cur_lib is not None and desig:
            components.append((desig, cur_lib, comment, params))
        cur_lib = kv.get("LibReference") or kv.get("DesignItemId") or "?"
        desig = None; comment = None; params = {}
    elif rid == 34 and kv.get("Name") == "Designator":
        desig = kv.get("Text")
    elif rid == 41 and kv.get("Name") == "Comment":
        comment = kv.get("Text")
    elif rid == 41 and kv.get("Name") in ("NetLabel", "Text", "Value"):
        pass
    elif rid in (44,):  # 元件结束标记（粗略）
        if cur_lib is not None and desig:
            components.append((desig, cur_lib, comment, params))
        cur_lib = None; desig = None; comment = None; params = {}
# 收尾
if cur_lib is not None and desig:
    components.append((desig, cur_lib, comment, params))

# 去重（同一位号可能多记录），保留出现
seen = set(); comps = []
for d, l, c, p in components:
    if d and d not in seen:
        seen.add(d); comps.append((d, l, c))

# 按位号前缀分组统计
from collections import defaultdict
by_pre = defaultdict(list)
for d, l, c in comps:
    m = re.match(r'([A-Za-z]+)', d)
    pre = m.group(1) if m else "?"
    by_pre[pre].append((d, l, c))

print("=== 元件总数（去重）:", len(comps))
print("\n=== 按位号前缀分类 ===")
for pre in sorted(by_pre):
    lst = sorted(by_pre[pre], key=lambda x: x[0])
    print(f"\n[{pre}] 共 {len(lst)} 个:")
    for d, l, c in lst[:200]:
        print(f"   {d:8s} {l:14s} {c or ''}")

# 关键芯片/U 类单独拎出
print("\n=== 关键芯片/模块（U/CN/J/Y/Q 类）===")
key_pre = ("U", "CN", "J", "Y", "Q", "IC", "CON", "P", "TP")
for d, l, c in sorted(comps, key=lambda x: x[0]):
    if re.match(r'^(' + '|'.join(key_pre) + r')\d', d):
        print(f"   {d:10s} {l:16s} {c or ''}")

# ---- 网络标签 / 电源端口 / 信号名（RECORD=15 电源、16 网络标签、41 文本）----
labels = []
for rid, kv in records:
    if rid in (15, 16):
        t = kv.get("Text")
        if t: labels.append(("NET" if rid == 16 else "PWR", t))
    elif rid == 41 and kv.get("Name") in ("Text", "NetLabel", "Net"):
        t = kv.get("Text")
        if t: labels.append(("TXT", t))
sig = sorted({t for _, t in labels if t and re.search(r"[A-Za-z0-9]", t) and len(t) >= 2})
print("\n=== 抽取到的网络/电源/文本标签（去重，前 200）===")
for s in sig[:200]:
    print("   ", s)
print("\n   ... 共", len(sig), "个唯一标签")

# ---- 写出 Markdown 元件清单 ----
OUT = r"D:\it\实习\电卫士\docs\02_现状基线\DDCJ-CPU_V102_原理图元件清单.md"
lines = []
lines.append("# DDCJ-CPU_V102（飞线后的图）原理图元件清单\n")
lines.append("> 来源：`原始资料/DDCJ-CPU_V102(飞线后的图).SchDoc`（Protel/Altium Schematic Binary v5.0）\n")
lines.append("> 提取方式：解析 SchDoc 二进制内嵌的明文 `|RECORD=…|` 记录（无需 Altium 即可读）。元件总数（去重）：%d\n" % len(comps))
lines.append("\n## 1 关键芯片/模块（与现状基线交叉验证）\n")
kpre = ("U","CN","J","Y","Q","MY","P","H","BT")
for d, l, c in sorted(comps, key=lambda x: x[0]):
    if re.match(r'^(' + '|'.join(kpre) + r')\d', d):
        lines.append(f"- **{d}** 类型 `{l}` 型号/注释 `{c or ''}`")
lines.append("\n## 2 元件分类统计\n")
for pre in sorted(by_pre):
    lst = sorted(by_pre[pre], key=lambda x: x[0])
    lines.append(f"### {pre} 类（{len(lst)} 个）\n")
    for d, l, c in lst:
        lines.append(f"- {d} `{l}` {c or ''}")
lines.append("\n## 3 验证要点（对照 我方产品现状基线_JCZD7_TPCX）\n")
lines.append("- **主控 U14**：原理图符号 `STM32F405RGT6`，实际料号 `GD32F303RE` → 印证基线 \u00a78 的 **Q15 风险**：STM32 的 31/47 脚为 VCAP1/VCAP2，GD32F303RE 同脚为 VSS，需核对 PCB 接地与退耦电容连接。")
lines.append("- **U26 WK2114**：4 通道 UART 扩展，印证基线硬件基线的串口扩展方案。")
lines.append("- **U39 DS1302ZM / U40 IC-FM25CL64(MB85RS16)**：RTC + FRAM，印证基线存储/RTC 描述（注意料号由 FM25CL64 变为 MB85RS16，容量/料号需核对）。")
lines.append("- **U13/U15/U16/U17 hr915320ae \u00d74**：RJ45 网络变压器 \u2192 印证基线 F6 的 4 路以太网（5 口交换）。")
lines.append("- **U1 LS15-23B12DR3 / MY1 LH15-10D0524-02 / U24 CJ78L05 / P1-P3 隔离 DC-DC**：电源树，印证 AC85~265V 宽压输入与 5V/24V/隔离供电。")
lines.append("- **K1-K7 继电器（K2=SRE-24VDC-SL-2C 闭锁继电器）、J1 433MHz 无线测温接收、G1-G7/TLP 光耦**：印证基线 F1 闭锁、F3 无线测温、开入/出口隔离。")
lines.append("- **H2 HDR-TH_2X30（60 针）**：与背板/屏的 32 端子同序连接，印证形态硬约束。")
open(OUT, "w", encoding="utf-8").write("\n".join(lines))
print("\n=== 已写出元件清单：", OUT, "===")
