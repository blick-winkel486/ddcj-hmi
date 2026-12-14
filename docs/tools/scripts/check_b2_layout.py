# -*- coding: utf-8 -*-
"""Board2 排版体检（与 reframe2_b2.py 同口径）：越框 / 框重叠 / 桩穿器件 / 网名压别家 / 文字出框"""
import json, os, sys
sys.path.insert(0, "D:/it/实习/电卫士/docs/99_构建脚本")
from reframe_b2 import text_w
from retext_b2 import MODULES
from wire_b2v2 import build_segs, NETLIST

HERE = os.path.dirname(os.path.abspath(__file__))
pins = {x['des']: x for x in json.load(open(os.path.join(HERE, 'b2_pins.json'), encoding='utf-8'))}
PAD = 18
body = {}
for des, c in pins.items():
    xs = [p['x'] for p in c['pins']] + [c['x']]
    ys = [p['y'] for p in c['pins']] + [c['y']]
    body[des] = (min(xs) - PAD, min(ys) - PAD, max(xs) + PAD, max(ys) + PAD)

frames, texts_meta = {}, []
for mod, devs, title, note in MODULES:
    x1 = min(body[d][0] for d in devs); y1 = min(body[d][1] for d in devs)
    x2 = max(body[d][2] for d in devs); y2 = max(body[d][3] for d in devs)
    w = max((x2 + 45) - (x1 - 45), text_w(title, 24) + 70, text_w(note, 11) + 24)
    low, high = y1 - 20, y2 + 60
    frames[mod] = (x1 - 45, low, x1 - 45 + w, high)
    texts_meta.append((mod, title, note, x1 - 37, high))

print("--- 1) 器件越框 ---")
bad = []
for mod, devs, title, note in MODULES:
    f = frames[mod]
    for d in devs:
        b = body[d]
        if not (b[0] >= f[0] and b[1] >= f[1] and b[2] <= f[2] and b[3] <= f[3]):
            bad.append((mod, d))
print("  ", len(bad), bad[:5])

print("--- 2) 框重叠 / 相邻框间距 < 30 ---")
ov, tight = [], []
ms = list(frames)
for i in range(len(ms)):
    for j in range(i + 1, len(ms)):
        a, b = frames[ms[i]], frames[ms[j]]
        if a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]:
            ov.append((ms[i], ms[j]))
        elif a[1] < b[1] and b[1] - a[3] < 30:
            tight.append((ms[i], ms[j], round(b[1] - a[3])))
        elif b[1] < a[1] and a[1] - b[3] < 30:
            tight.append((ms[j], ms[i], round(a[1] - b[3])))
print("   overlaps:", ov, " tight(<30):", tight)

print("--- 3) 桩尖进入其它器件本体 ---")
segs, missing = build_segs(pins)
hits = []
for (x1, y1, x2, y2, net) in segs:
    for des, b in body.items():
        if b[0] - 2 <= x1 <= b[2] + 2 and b[1] - 2 <= y1 <= b[3] + 2:
            continue
        if b[0] <= x2 <= b[2] and b[1] <= y2 <= b[3]:
            hits.append((net, (x2, y2), des)); break
print("  ", len(hits), hits[:5])

print("--- 4) 网名压到「非本网络」的器件 ---")
own = {}
for des, pnum, net in NETLIST:
    own.setdefault(net, set()).add(des)
press, idx = [], 0
for des, pnum, net in NETLIST:
    c = pins.get(des)
    if not c:
        continue
    pin = next((q for q in c['pins'] if str(q['num']) == str(pnum)), None)
    if not pin:
        continue
    x1, y1, x2, y2 = segs[idx][:4]; idx += 1
    mx, my = (x1 + x2) / 2, (y1 + y2) / 2
    tw = text_w(net, 11)
    tb = (mx - tw / 2, my - 11, mx + tw / 2, my + 4)
    for other, b in body.items():
        if other in own.get(net, set()):
            continue
        if tb[0] < b[2] and b[0] < tb[2] and tb[1] < b[3] and b[1] < tb[3]:
            press.append((net, des, other)); break
print("  ", len(press), press[:5])

print("--- 5) 文字出框 / 压到器件 ---")
over, onpart = [], []
for mod, title, note, tx, top in texts_meta:
    f = frames[mod]
    # 文字沿 +y 向上延伸（y 越大越靠上）：占 [y-4, y+fs]
    ttb = (tx - 8, top - 28 - 4, tx - 8 + text_w(title, 24), top - 28 + 24)
    ntb = (tx - 8, top - 50 - 4, tx - 8 + text_w(note, 11), top - 50 + 11)
    for name, tb in (("title", ttb), ("note", ntb)):
        if tb[2] > f[2] or tb[3] > f[3] or tb[0] < f[0] or tb[1] < f[1]:
            over.append((mod, name))
        for d, b in body.items():
            if tb[0] < b[2] and b[0] < tb[2] and tb[1] < b[3] and b[1] < tb[3]:
                onpart.append((mod, name, d))
print("   overflow:", over, " overlapping part:", onpart[:6])
