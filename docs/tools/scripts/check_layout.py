# -*- coding: utf-8 -*-
"""布局体检：模块包含性 / 器件是否互相压盖 / 框内留白比例"""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from relayout_linux import FRAMES, POS  # noqa

MODULE_OF = {}
BLOCKS = {
    'A': ['J25', 'F1', 'D2', 'C1', 'D1'],
    'B': ['U1', 'D7', 'L1', 'C2'],
    'C': ['U2', 'C4', 'L2', 'C3', 'RFB1', 'RFB2'],
    'D': ['JUSB1', 'U10', 'RDP1', 'RDM1'],
    'E': ['U3', 'C9', 'RA1', 'RB1', 'D3', 'RFS1', 'RFS2', 'RT1', 'JP3'],
    'F': ['JDBG1'],
    'G': ['JUSB2', 'RCC1', 'RCC2'],
    'H': ['J2'],
}
for k, v in BLOCKS.items():
    for d in v:
        MODULE_OF[d] = k

pins = {x['des']: x for x in json.load(open(os.path.join(HERE, 'linux_pins.json'), encoding='utf-8'))}


def bbox(des):
    p = pins[des]
    xs = [q['x'] for q in p['pins']] or [p['x']]
    ys = [q['y'] for q in p['pins']] or [p['y']]
    return min(xs), min(ys), max(xs), max(ys)


print('== 1. 模块包含性（器件引脚包围盒必须落在自己模块框内）==')
ok = True
for i, key in enumerate('ABCDEFGH'):
    fx, fy, fw, fh = FRAMES[i]
    for des in BLOCKS[key]:
        x1, y1, x2, y2 = bbox(des)
        inside = fx <= x1 and x2 <= fx + fw and fy <= y1 and y2 <= fy + fh
        if not inside:
            ok = False
            print('  ✗ %-6s 越界 器件(%d,%d)-(%d,%d) 框(%d,%d,%d,%d)'
                  % (des, x1, y1, x2, y2, fx, fy, fw, fh))
print('  全部在框内' if ok else '  ↑ 有越界')

print('\n== 2. 框之间是否重叠 ==')
ov = 0
for i in range(len(FRAMES)):
    for j in range(i + 1, len(FRAMES)):
        ax, ay, aw, ah = FRAMES[i]
        bx, by, bw, bh = FRAMES[j]
        x = max(0, min(ax + aw, bx + bw) - max(ax, bx))
        y = max(0, min(ay + ah, by + bh) - max(ay, by))
        if x and y:
            ov += 1
            print('  重叠:', 'ABCDEFGH'[i], 'ABCDEFGH'[j], x * y)
print('  无重叠' if not ov else '  ↑ 有重叠')

print('\n== 3. 器件是否互相压盖（按引脚包围盒 + 20 余量）==')
des_all = sorted(pins)
clash = 0
for i in range(len(des_all)):
    for j in range(i + 1, len(des_all)):
        a, b = des_all[i], des_all[j]
        ax1, ay1, ax2, ay2 = bbox(a)
        bx1, by1, bx2, by2 = bbox(b)
        ox = min(ax2, bx2) - max(ax1, bx1)
        oy = min(ay2, by2) - max(ay1, by1)
        if ox > -20 and oy > -20:
            clash += 1
            print('  太近/压盖: %-6s %-6s  间隙 x=%d y=%d' % (a, b, -ox, -oy))
print('  无压盖' if not clash else '  ↑ 需调')

print('\n== 4. 每个模块框内的"内容占用率" ==')
for i, key in enumerate('ABCDEFGH'):
    fx, fy, fw, fh = FRAMES[i]
    xs, ys = [], []
    for des in BLOCKS[key]:
        x1, y1, x2, y2 = bbox(des)
        xs += [x1, x2]; ys += [y1, y2]
    cw, ch = max(xs) - min(xs), max(ys) - min(ys)
    print('  %s 框 %4dx%-4d 内容 %4dx%-4d  横向占 %2d%%  纵向占 %2d%%'
          % (key, fw, fh, cw, ch, round(cw / fw * 100), round(ch / fh * 100)))
