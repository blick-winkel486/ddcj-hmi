# -*- coding: utf-8 -*-
"""正确解析 Altium SchDoc：按文件顺序给所有记录赋全局序号 gi，
元件 RECORD=1 的 gi 即引脚 RECORD=2 的 OwnerIndex。
抽取：元件 + MCU 引脚信号名 + 关键模块引脚 + 网络标签/端口文本。
"""
import re, os

SRC = r"D:\it\实习\电卫士\docs\02_现状基线\DDCJ-CPU_V102(飞线后的图).SchDoc"
OUT = r"D:\it\实习\电卫士\docs\02_现状基线\DDCJ-CPU_V102_引脚与网络.md"

data = open(SRC, "rb").read()
positions = [m.start() for m in re.finditer(rb"RECORD=", data)] + [len(data)]

def kv(chunk):
    d = {}
    for m in re.finditer(rb"([A-Za-z0-9_]+)=([^|]*)", chunk):
        k = m.group(1).decode("latin-1", "ignore")
        v = m.group(2).decode("utf-8", "ignore").strip()
        d[k] = v
    return d

gi = 0
comp_by_gi = {}      # gi -> (IndexInSheet, LibReference, DesignItemId)
pins = []            # (owner_gi, pin_no, name)
text_objs = []       # (rtype, text)  网络标签/端口/注释的文本

for i in range(len(positions) - 1):
    chunk = data[positions[i]:positions[i + 1]]
    m = re.match(rb"RECORD=(\d+)", chunk)
    if not m:
        continue
    gi += 1
    rt = int(m.group(1))
    d = kv(chunk)
    if rt == 1:
        comp_by_gi[gi] = (d.get("IndexInSheet", ""), d.get("LibReference", ""), d.get("DesignItemId", ""))
    elif rt == 2:
        pins.append((gi, d.get("OwnerIndex", ""), d.get("Designator", ""), d.get("Name", "")))
    elif rt in (7, 11, 41):
        t = d.get("Text", "")
        if t:
            text_objs.append((rt, t))

# 解析引脚归属：pin[1] = OwnerIndex -> 找 comp_by_gi 中 gi==OwnerIndex
def owner_desig(owner_gi):
    rec = comp_by_gi.get(int(owner_gi) if owner_gi.isdigit() else -1)
    return rec

# 收集 U14（STM32F405RGT6 符号）的 gi
u14_gi = None
for g, (idx, lib, di) in comp_by_gi.items():
    if "STM32F405" in lib or "STM32F405" in di:
        u14_gi = g
        break

u14_pins = []
for p_gi, owner, pno, pname in pins:
    if int(owner) + 1 == u14_gi:
        u14_pins.append((pno, pname))

# 关键模块元件的 gi -> designator（通过 IndexInSheet 间接；这里直接按 LibReference 命中）
key_libs = ["WK2114", "DS1302ZM", "IC-FM25CL64", "hr915320ae"]
key_gi = {}
for g, (idx, lib, di) in comp_by_gi.items():
    for k in key_libs:
        if k in lib or k in di:
            key_gi.setdefault(k, g)

# 网络标签/端口文本去重（RECORD=7 与 11 文本可能为空，这里把 41 中含 GPIO 的也挑出来）
net_texts = sorted({t for rt, t in text_objs if rt in (7, 11) and t})
gpio_texts = sorted({t for rt, t in text_objs if re.match(r'^(PA|PB|PC|PD|PE|PF|PG|NRST|BOOT|V[CD][0-9A-Z]|GND|SWD|TCK|TMS|TDI|TDO|VDDA|VSSA)', t or '')})

out = []
out.append("# DDCJ-CPU_V102 原理图 · 引脚与网络抽取（v2）\n")
out.append(f"> 来源：`{os.path.basename(SRC)}` Protel/Altium Sch Binary v5.0 明文抽取\n")
out.append(f"> 元件 {len(comp_by_gi)} · 引脚 {len(pins)} · U14 引脚 {len(u14_pins)} · 网络/端口文本 {len(net_texts)}\n")

out.append("\n## 一、U14（STM32F405RGT6 符号 / 实装 GD32F303RE）引脚信号名\n")
out.append("| 引脚号 | 信号名(原理图) |")
out.append("| --- | --- |")
for pno, pname in sorted(u14_pins, key=lambda x: (len(x[0]), x[0])):
    out.append(f"| {pno} | {pname} |")

out.append("\n## 二、关键模块引脚（按 LibReference 命中）\n")
for k, g in key_gi.items():
    pp = [(pno, pname) for p_gi, owner, pno, pname in pins if int(owner) + 1 == g]
    out.append(f"\n### {k}  (gi={g}, 引脚 {len(pp)})\n")
    out.append("| 引脚号 | 信号名 |")
    out.append("| --- | --- |")
    for pno, pname in sorted(pp, key=lambda x: (len(x[0]), x[0])):
        out.append(f"| {pno} | {pname} |")

out.append("\n## 三、网络/端口标签文本（RECORD=7/11）\n")
if net_texts:
    for t in net_texts:
        out.append(f"- {t}")
else:
    out.append("> 该版本原理图网络标签文本字段为空（v5.0 以坐标存储），无法离线抽取，需以 PCB/Netlist 或嘉立创 PDF 视觉核对。\n")

out.append("\n## 四、散落的 GPIO/电源类文本（RECORD=41 注释）\n")
for t in gpio_texts[:200]:
    out.append(f"- {t}")

txt = "\n".join(out)
open(OUT, "w", encoding="utf-8").write(txt)
print("written", len(txt), "bytes")
print("u14_gi", u14_gi, "u14_pins", len(u14_pins))
print("key_gi", key_gi)
print("net_texts", len(net_texts), "gpio_texts", len(gpio_texts))
