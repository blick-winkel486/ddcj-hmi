# -*- coding: utf-8 -*-
"""布线友好性度量：总飞线长度 + 飞线交叉数 + 按区拥堵。"""
import json, io, math, itertools, sys

WS = 'D:/it/实习/电卫士/'
PWR = {'GND', '+12V', '+12V_IN', '+5V_SYS', '+5V_USB', '+3V3_SYS', '+3V3_CAM',
       '+18.6V_BL', '1V0_PHY', 'DVDD_RG', 'REG_OUT', 'AVDD_2V8', 'DOVDD_1V8',
       'DVDD_1V2', 'VBUS_OTG', 'CAM_PWR_G', 'VCC_RTC_CODE', 'VCC12V_DCIN', 'VCC_3V3', 'VCC_1V8'}

def load_netlist():
    d = json.load(io.open(WS + '硬件资料/引脚连接图.txt', encoding='utf-8'))
    nets = {}
    for n in d['nets']:
        name = n['name']
        if name in PWR:
            continue
        devs = []
        for m in n['members']:
            dv = m.split('.')[0]
            if dv == 'J2':
                dv = 'P5'
            if dv not in devs:
                devs.append(dv)
        if len(devs) > 1:
            nets[name] = devs
    return nets

def load_pos(path):
    d = json.load(io.open(path, encoding='utf-8'))
    return {p['ref']: (p['x'], p['y'], p['w'], p['h'], p['rot'] if 'rot' in p else 0)
            for p in d['parts']}

def mst_len(pts):
    if len(pts) < 2:
        return 0.0
    used = [0]
    left = list(range(1, len(pts)))
    tot = 0.0
    while left:
        best, bd = None, 1e18
        for i in used:
            for j in left:
                d = math.hypot(pts[i][0] - pts[j][0], pts[i][1] - pts[j][1])
                if d < bd:
                    bd, best = d, j
        tot += bd
        used.append(best)
        left.remove(best)
    return tot

def seg_cross(a, b, c, d):
    def ccw(p, q, r):
        return (r[1] - p[1]) * (q[0] - p[0]) - (q[1] - p[1]) * (r[0] - p[0])
    d1, d2 = ccw(a, b, c), ccw(a, b, d)
    d3, d4 = ccw(c, d, a), ccw(c, d, b)
    return ((d1 > 0) != (d2 > 0)) and ((d3 > 0) != (d4 > 0))

def evaluate(nets, pos, label):
    tot = 0.0
    segs = []
    per_net = []
    miss = []
    for name, devs in nets.items():
        pts = []
        for dv in devs:
            if dv not in pos:
                continue
            pts.append((pos[dv][0], pos[dv][1]))
        if len(pts) < 2:
            if devs and any(dv not in pos for dv in devs):
                miss.append(name)
            continue
        L = mst_len(pts)
        tot += L
        per_net.append((L, name, len(pts)))
        if len(pts) == 2:
            segs.append((pts[0], pts[1], name))
    cross = 0
    cl = []
    for i in range(len(segs)):
        for j in range(i + 1, len(segs)):
            if segs[i][2] == segs[j][2]:
                continue
            if seg_cross(segs[i][0], segs[i][1], segs[j][0], segs[j][1]):
                cross += 1
                if len(cl) < 6:
                    cl.append(segs[i][2] + ' x ' + segs[j][2])
    per_net.sort(reverse=True)
    print('--- %s ---' % label)
    print('  信号网络 %d  总飞线 %.0f mm  平均 %.1f mm  交叉 %d'
          % (len(per_net), tot, tot / max(1, len(per_net)), cross))
    print('  最长 6 条：')
    for L, n, k in per_net[:6]:
        print('    %-28s %5.0f mm  (%d 端)' % (n, L, k))
    if cl:
        print('  交叉示例：', '; '.join(cl))
    return tot, cross

if __name__ == '__main__':
    nets = load_netlist()
    print('信号网络（>1 端，排除电源/地）:', len(nets))
    pos = load_pos(WS + 'docs/99_构建脚本/pcb_baseline_bottom.json')
    pos.update({p['ref']: (p['x'], p['y'], p['w'], p['h'], p.get('rot', 0))
                for p in json.load(io.open(WS + 'docs/99_构建脚本/pcb_baseline_top.json',
                                           encoding='utf-8'))['parts']})
    evaluate(nets, pos, '当前布局')
    for extra in sys.argv[1:]:
        print('\n(对比文件)', extra)
        evaluate(nets, load_pos(extra), extra)
