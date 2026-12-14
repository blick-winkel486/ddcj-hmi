# -*- coding: utf-8 -*-
"""约束松弛：锚点固定，卫星件按 courtyard + 间距表推开，弱拉回锚点。"""
import json, io, re, math

WS = 'D:/it/实习/电卫士/docs/99_构建脚本/'

FP = [
    ('YM568_232P', 61.0, 61.0), ('FPC-SMD_40P', 24.4, 6.4), ('FPC-SMD_24P', 14.5, 6.4),
    ('FPC-SMD_6P', 5.5, 6.4), ('CONN-TH_LAIL-PZ2.54-4P', 12.0, 3.0), ('CONN-TH_8P-P2.00', 20.0, 9.0),
    ('CONN-TH_4P-P2.50', 13.0, 8.0), ('USB-C_SMD', 10.0, 8.5), ('KEY-SMD_4P', 8.6, 7.2),
    ('HDR-TH_2P', 6.0, 3.0), ('SMD-16P_L12.8', 13.5, 7.3), ('IND-SMD_L11.5', 12.0, 10.5),
    ('IND-SMD_L5.0', 5.4, 5.4), ('IND-SMD_L2.5', 2.8, 2.3), ('CAP-SMD_BD6.3', 7.0, 7.0),
    ('VQFN-48', 6.5, 6.5), ('SOIC-8', 5.4, 4.4), ('SOT-89-5', 4.9, 2.9), ('SOT-23-6', 3.2, 2.0),
    ('SOT-23-5', 3.3, 2.1), ('SOT-23-3', 3.2, 1.7), ('SMA_L4.5', 4.9, 3.1), ('SMA_L4.4', 4.8, 3.0),
    ('SMB_L4.3', 4.7, 4.0), ('SOD-123F', 3.0, 1.9), ('SOD-123_', 3.0, 1.9), ('SOD-323', 2.0, 1.6),
    ('OSC-SMD_4P', 3.5, 2.8), ('F2920', 5.6, 3.3), ('F0603', 1.9, 1.1), ('R0805', 2.3, 1.55),
    ('C0805', 2.3, 1.55), ('C1206', 3.5, 1.9), ('R0603', 1.9, 1.1), ('C0603', 1.9, 1.1),
]

def fsize(n):
    for p, w, h in FP:
        if p in n:
            return w, h
    return 2.2, 1.4

def kg(p):
    if 'R0603' in p or 'C0603' in p or 'F0603' in p or 'R0805' in p or 'C0805' in p:
        return 'passive'
    if 'SOD-323' in p or 'SOD-123' in p or 'SMA' in p or 'SMB' in p or 'SOT-23-3' in p:
        return 'passive'
    if 'SOT-23' in p or 'SOT-89' in p or 'SOIC' in p or 'VQFN' in p or 'OSC' in p:
        return 'ic'
    if 'IND' in p or 'CAP-SMD' in p or 'F2920' in p:
        return 'power'
    return 'connector'

rows = []
for line in io.open(WS + '_devlist.txt', encoding='utf-8').read().replace('\r', '').split('\n'):
    if not line.strip():
        continue
    ref, x, y, rot, side, fp = line.split('~')
    w, h = fsize(fp)
    rows.append(dict(ref=ref, x=float(x), y=float(y), rot=int(round(float(rot))) % 360,
                     side=side, w=w, h=h, k=kg(fp), fp=fp))

# 锚点：面积>=6 且 class 为 ic/connector/power
LOCK = set(['U11', 'CN1', 'U12', 'U5', 'U7', 'P5', 'J3', 'SW1', 'SW2', 'H1', 'J1',
            'U10', 'T1', 'X1', 'U9', 'U13', 'U14', 'U2', 'U4', 'L1', 'L2', 'L4', 'L5',
            'U3', 'U6', 'U8', 'Q1', 'Q2', 'C2', 'C13', 'F1', 'C22', 'D11'])
# 锚点手动修正（越界 / keepout / 让位）
MV = {'U5': (43.0, 17.75), 'U8': (33.25, 27.5),
      'U2': (-20.0, -42.0), 'U4': (-5.0, -42.0),
      'L1': (-20.0, -52.0), 'L2': (-5.0, -52.0),
      'C2': (-32.0, -44.0), 'C13': (-38.0, -52.0),
      'X1': (-34.0, -6.0), 'U3': (28.0, 36.75), 'U6': (28.0, 32.75),
      'C22': (43.5, -40.0), 'D11': (34.0, 42.0),
      'U13': (40.5, -14.0), 'U14': (40.5, -22.0),
      'L4': (34.25, -14.0), 'L5': (34.25, -22.0)}

for r in rows:
    if r['ref'] in MV:
        r['x'], r['y'] = MV[r['ref']]

GAP = {('passive', 'passive'): 0.40, ('passive', 'ic'): 0.60, ('ic', 'ic'): 1.00,
       ('passive', 'power'): 0.60, ('power', 'power'): 0.90, ('passive', 'connector'): 0.70,
       ('ic', 'connector'): 0.90, ('power', 'connector'): 0.90, ('power', 'ic'): 0.90,
       ('connector', 'connector'): 0.90, ('ic', 'module'): 1.00, ('passive', 'module'): 0.60,
       ('connector', 'module'): 0.90, ('power', 'module'): 0.90, ('module', 'module'): 1.00}

SPACING = {"passive-passive": 0.35, "passive-ic": 0.55, "ic-ic": 0.95,
           "passive-power": 0.55, "power-power": 0.85, "passive-connector": 0.65,
           "ic-connector": 0.85, "power-connector": 0.85, "power-ic": 0.85,
           "connector-connector": 0.85, "ic-module": 0.95, "passive-module": 0.55,
           "connector-module": 0.85, "power-module": 0.85, "module-module": 1.00}

def gap(a, b):
    key = tuple(sorted([a['k'], b['k']]))
    return GAP.get(key, 0.80)

EDGE, KEEP = 0.8, 30.5

def fixed(r):
    return r['ref'] in LOCK

# 初始：卫星 = 非 lock
sat = [r for r in rows if not fixed(r)]
anc = [r for r in rows if fixed(r)]

# 归属锚点：同侧最近
def owner(s):
    best, bd = None, 1e9
    for a in anc:
        if a['side'] != s['side'] or a['ref'] == 'U11':
            continue
        d = math.hypot(s['x'] - a['x'], s['y'] - a['y'])
        if d < bd:
            bd, best = d, a
    return best or next(a for a in anc if a['ref'] == 'U11')

home = {s['ref']: owner(s) for s in sat}

def rw(r):
    return (r['h'], r['w']) if r['rot'] in (90, 270) else (r['w'], r['h'])

def clamp(s):
    ww, hh2 = rw(s)
    hw, hh = ww / 2, hh2 / 2
    s['x'] = max(-48 + EDGE + hw, min(48 - EDGE - hw, s['x']))
    s['y'] = max(-78 + EDGE + hh, min(78 - EDGE - hh, s['y']))
    if s['side'] == 'B':
        kx, ky = KEEP + hw + 1.0, KEEP + hh + 1.0
        if -kx < s['x'] < kx and -ky < s['y'] < ky:
            dl, dr = abs(s['x'] + kx), abs(s['x'] - kx)
            db, dt = abs(s['y'] + ky), abs(s['y'] - ky)
            m = min(dl, dr, db, dt)
            if m == dl:
                s['x'] = -kx
            elif m == dr:
                s['x'] = kx
            elif m == db:
                s['y'] = -ky
            else:
                s['y'] = ky

for it in range(2000):
    moved = 0.0
    # 卫星 vs 卫星
    for i in range(len(sat)):
        for j in range(i + 1, len(sat)):
            a, b = sat[i], sat[j]
            if a['side'] != b['side']:
                continue
            g = gap(a, b)
            aw_, ah_ = rw(a); bw_, bh_ = rw(b)
            dx = b['x'] - a['x']
            dy = b['y'] - a['y']
            ox = (aw_ + bw_) / 2 + g - abs(dx)
            oy = (ah_ + bh_) / 2 + g - abs(dy)
            if ox > 0 and oy > 0:
                if ox < oy:
                    push = (ox / 2 + 0.02) * (1 if dx >= 0 else -1)
                    a['x'] -= push
                    b['x'] += push
                    moved += ox
                else:
                    push = (oy / 2 + 0.02) * (1 if dy >= 0 else -1)
                    a['y'] -= push
                    b['y'] += push
                    moved += oy
    # 卫星 vs 锚点
    for s in sat:
        for a in anc:
            if a['side'] != s['side'] or a is s:
                continue
            g = gap(s, a)
            sw_, sh_ = rw(s); aw_, ah_ = rw(a)
            dx = s['x'] - a['x']
            dy = s['y'] - a['y']
            ox = (sw_ + aw_) / 2 + g - abs(dx)
            oy = (sh_ + ah_) / 2 + g - abs(dy)
            if ox > 0 and oy > 0:
                if ox < oy:
                    s['x'] += (ox + 0.02) * (1 if dx >= 0 else -1)
                    moved += ox
                else:
                    s['y'] += (oy + 0.02) * (1 if dy >= 0 else -1)
                    moved += oy
    # 弱拉回锚点
    for s in sat:
        a = home[s['ref']]
        dx, dy = a['x'] - s['x'], a['y'] - s['y']
        d = math.hypot(dx, dy) or 1
        if d > 22:
            s['x'] += dx / d * 0.10
            s['y'] += dy / d * 0.10
        clamp(s)
    if moved < 0.05:
        break

for s in sat:
    s['x'] = round(s['x'] / 0.25) * 0.25
    s['y'] = round(s['y'] / 0.25) * 0.25
    clamp(s)

print('iters', it, 'moved', round(moved, 3))

# 输出新 placement 给 checker
def build(side):
    parts = []
    for r in rows:
        if r['side'] != side:
            continue
        parts.append({"ref": r['ref'], "x": r['x'], "y": r['y'], "w": r['w'], "h": r['h'],
                      "rot": r['rot'], "class": ('module' if r['ref'] == 'U11' else
                                                 ('connector' if r['k'] == 'connector' else
                                                  ('ic' if r['k'] == 'ic' else
                                                   ('power' if r['k'] == 'power' else 'passive'))))}) 
    return {"board": {"w": 96, "h": 156, "edge_clearance": EDGE, "grid": 0.25, "origin": [-48, -78]},
            "spacing": SPACING,
            "parts": parts,
            "keepouts": [{"name": "core", "rect": [-KEEP, -KEEP, KEEP, KEEP], "allow": ["U11"], "side": "both"}]}

io.open(WS + '_place_bottom.json', 'w', encoding='utf-8').write(json.dumps(build('B'), ensure_ascii=False))
io.open(WS + '_place_top.json', 'w', encoding='utf-8').write(json.dumps(
    {k: v for k, v in build('T').items() if k != 'keepouts'}, ensure_ascii=False))

# 变更清单（只输出动过的）
chg = []
for r in rows:
    ref, x, y = r['ref'], r['x'], r['y']
    chg.append([ref, round(x, 2), round(y, 2), r['rot'], r['side']])
io.open(WS + '_newpos.json', 'w', encoding='utf-8').write(json.dumps(chg, ensure_ascii=False))
print('parts', len(chg))
