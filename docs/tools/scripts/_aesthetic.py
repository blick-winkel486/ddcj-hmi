# -*- coding: utf-8 -*-
"""美观度度量：对齐 / 等距 / 朝向一致 / 同构对称 / 落格。
判据来源：pcbpilot `pcb aesthetics`（对齐、朝向、等距、同构子电路对称、落格）
         + pcb-layout-design §4（One row = same size, rotation and centre line; pitch table; 0.25 栅格）
输出 5 个 0-100 的分项，只报告不改动。
"""
import json, io, math, re, collections, sys

BW, BH = 96.0, 156.0
TOL_AXIS = 0.30      # 认为"共线"的容差（mm）
TOL_PITCH = 0.25     # 认为"等距"的容差（相对中位数）
GRID = 0.25

parts = []
for f, s in (('pcb_baseline_top.json', 1), ('pcb_baseline_bottom.json', 2)):
    b = json.load(io.open('docs/99_构建脚本/' + f, encoding='utf-8'))
    for p in b['parts']:
        q = dict(p); q['side'] = s
        parts.append(q)


def dims(p):
    return (p['h'], p['w']) if p['rot'] in (90, 270) else (p['w'], p['h'])


# ---------- 1. 对齐：把同层、同类型(size)的器件按 x 或 y 聚类，看有多少落在同一条中心线上 ----------
groups = collections.defaultdict(list)
for p in parts:
    if p['ref'] == 'U11':
        continue
    w, h = dims(p)
    groups[(p['side'], round(w, 2), round(h, 2), p['rot'])].append(p)

aligned = 0
total = 0
for k, lst in groups.items():
    if len(lst) < 3:
        continue
    total += len(lst)
    xs = collections.Counter(round(p['x'] / TOL_AXIS) for p in lst)
    ys = collections.Counter(round(p['y'] / TOL_AXIS) for p in lst)
    same_x = sum(v for v in xs.values() if v >= 3)
    same_y = sum(v for v in ys.values() if v >= 3)
    aligned += max(same_x, same_y)
align_score = 100.0 * aligned / total if total else 0

# ---------- 2. 等距：同一条线上的邻居间距标准差 ----------
pitches = []
for k, lst in groups.items():
    if len(lst) < 3:
        continue
    byx = collections.defaultdict(list)
    byy = collections.defaultdict(list)
    for p in lst:
        byx[round(p['x'] / TOL_AXIS)].append(p)
        byy[round(p['y'] / TOL_AXIS)].append(p)
    for d, axis in ((byx, 'y'), (byy, 'x')):
        for key, g in d.items():
            if len(g) < 3:
                continue
            g.sort(key=lambda q: q[axis])
            gaps = [g[i + 1][axis] - g[i][axis] for i in range(len(g) - 1)]
            if len(gaps) >= 2:
                med = sorted(gaps)[len(gaps) // 2]
                for gp in gaps:
                    pitches.append(abs(gp - med))
equi_score = 100.0 * (1 - min(1.0, (sum(pitches) / len(pitches)) / 1.0)) if pitches else 0

# ---------- 3. 朝向一致：同类封装是否同旋转 ----------
rot_ok = 0
rot_all = 0
for k, lst in groups.items():
    if len(lst) < 2:
        continue
    rot_all += len(lst)
    cnt = collections.Counter(p['rot'] for p in lst)
    rot_ok += max(cnt.values())
rot_score = 100.0 * rot_ok / rot_all if rot_all else 0

# ---------- 4. 落格：坐标是否在 0.25 栅格 ----------
on_grid = 0
for p in parts:
    if abs(p['x'] / GRID - round(p['x'] / GRID)) < 0.02 and abs(p['y'] / GRID - round(p['y'] / GRID)) < 0.02:
        on_grid += 1
grid_score = 100.0 * on_grid / len(parts)

# ---------- 5. 同构对称：U2/U4 双 buck 逐个对应件的相对坐标差 ----------
U2 = {'C1': (-24.50, -41.00), 'C10': (-20.50, -37.00), 'C5': (-24.50, -37.00),
      'R4': (-18.20, -34.50), 'R7': (-16.20, -34.50), 'C2': (-31.50, -40.00),
      'C11': (-20.50, -46.50), 'R3': (-22.50, -46.50), 'C12': (-24.50, -46.50),
      'R2': (-18.50, -46.50), 'R6': (-16.50, -46.50), 'D1': (-28.00, -46.00),
      'R5': (-18.50, -37.00)}
U4 = {'C16': (-9.50, -41.00), 'C3': (-5.50, -37.00), 'C17': (-9.50, -37.00),
      'R15': (-3.20, -34.50), 'R18': (-1.20, -34.50), 'C15': (-13.00, -40.00),
      'C20': (-5.50, -46.50), 'R14': (-7.50, -46.50), 'C21': (-9.50, -46.50),
      'R12': (-3.50, -46.50), 'R17': (-1.50, -46.50), 'D3': (-13.00, -46.00),
      'R16': (-3.50, -37.00)}
PAIR = [('C1', 'C16'), ('C10', 'C3'), ('C5', 'C17'), ('R4', 'R15'), ('R7', 'R18'),
        ('C11', 'C20'), ('R3', 'R14'), ('C12', 'C21'), ('R2', 'R12'), ('R6', 'R17')]
devs = []
for a, b in PAIR:
    dx = U2[a][0] - (-20.0); dy = U2[a][1] - (-42.0)
    ex = U4[b][0] - (-5.0);  ey = U4[b][1] - (-42.0)
    devs.append(math.hypot(dx - ex, dy - ey))
sym_score = 100.0 * (1 - min(1.0, (sum(devs) / len(devs)) / 3.0))

print('=' * 62)
print('  布局美观度度量（0-100，越高越整齐）')
print('=' * 62)
print('  对齐率      %5.1f   同尺寸器件落在同一中心线上的比例' % align_score)
print('  等距度      %5.1f   同行/列相邻间距与中位数的平均偏差' % equi_score)
print('  朝向一致    %5.1f   同封装组内旋转一致的比例' % rot_score)
print('  落格率      %5.1f   坐标落在 0.25 mm 栅格上的比例' % grid_score)
print('  双 buck 对称 %5.1f    U2/U4 对应卫星的相对坐标平均偏差' % sym_score)
print('-' * 62)
print('  综合        %5.1f' % ((align_score + equi_score + rot_score + grid_score + sym_score) / 5))
print()
print('双 buck 对应件相对坐标偏差（mm，理想 0）：')
for (a, b), dv in zip(PAIR, devs):
    print('  %-4s ↔ %-4s  %5.2f' % (a, b, dv))
