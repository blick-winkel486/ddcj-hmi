# -*- coding: utf-8 -*-
"""board2 STM32 最小核心板 —— 全量接线生成器 v2（Route B：每引脚短桩 + 网络符号）。

v1 的坑（全部在本版修复）：
  1. 桩线方向按"器件中心→引脚"向量猜，密集引脚列上会沿着引脚列画长桩，
     穿过相邻引脚 → 不同网络的线重叠 → EDA 把同几何路径的线合并成一根并只保留一个网络名。
  2. 桩长固定 60，J2/U1 的 10mil 引脚间距下必撞。
  3. NETS 里 U1.20 是 PB2 不是 VBAT，被误接到 +3V3；VBAT(U1.1) 反而没接。

v2 规则：
  - 方向只取"垂直于引脚所在列/行"的那一轴（列→水平，行→垂直），优先朝器件外侧。
  - 同一列/行内已接引脚按坐标排序，桩长 20/40 交替 → 相邻符号必然 ≥20 间距。
  - 硬约束：桩路不得穿过任何其它引脚；桩尖距任何其它引脚 ≥12；桩尖距已占桩尖 ≥20。
  - 候选长度依次回退，找不到合法位置就报出来人工处理。
"""
import json, os

HERE = os.path.dirname(os.path.abspath(__file__))
placed = json.load(open(os.path.join(HERE, 'stm32_placed.json'), encoding='utf-8'))
pins = json.load(open(os.path.join(HERE, 'stm32_pins.json'), encoding='utf-8'))

# ---------------------------------------------------------------- 网络定义
NETS = {
    'VIN':   ['J3.1', 'U2.3', 'C7.1'],
    '+3V3':  ['U2.2', 'U2.4', 'C8.1', 'U1.9', 'U1.24', 'U1.36', 'U1.48', 'U1.1',
              'C4.1', 'C5.1', 'C6.1', 'R1.1', 'J1.1', 'R3.1', 'J2.1', 'J2.22'],
    'GND':   ['J3.2', 'U2.1', 'C7.2', 'C8.2', 'U1.8', 'U1.23', 'U1.35', 'U1.47',
              'C4.2', 'C5.2', 'C6.2', 'C1.2', 'C2.2', 'C3.2', 'SW1.3', 'SW1.4',
              'R2.2', 'J1.4', 'D1.2', 'D2.2', 'J2.2', 'J2.21', 'J2.39', 'J2.40'],
    'NRST':  ['U1.7', 'R1.2', 'C3.1', 'SW1.1', 'SW1.2', 'J2.37'],
    'BOOT0': ['U1.44', 'R2.1', 'J2.38'],
    'OSC_IN':  ['Y1.1', 'U1.5', 'C1.1'],
    'OSC_OUT': ['Y1.2', 'U1.6', 'C2.1'],
    'SWDIO': ['J1.2', 'U1.34'],
    'SWCLK': ['J1.3', 'U1.37'],
    'LED_PWR':  ['R3.2', 'D1.1'],
    'LED_USER': ['R4.2', 'D2.1'],
    'PC13':  ['U1.2', 'R4.1', 'J2.36'],
}
GPIO = [('3', '10', 'PA0'), ('4', '11', 'PA1'), ('5', '12', 'PA2'), ('6', '13', 'PA3'),
        ('7', '14', 'PA4'), ('8', '15', 'PA5'), ('9', '16', 'PA6'), ('10', '17', 'PA7'),
        ('11', '18', 'PB0'), ('12', '19', 'PB1'), ('13', '21', 'PB10'), ('14', '22', 'PB11'),
        ('15', '25', 'PB12'), ('16', '26', 'PB13'), ('17', '27', 'PB14'), ('18', '28', 'PB15'),
        ('19', '29', 'PA8'), ('20', '30', 'PA9'), ('23', '31', 'PA10'), ('24', '32', 'PA11'),
        ('25', '33', 'PA12'), ('26', '38', 'PA15'), ('27', '39', 'PB3'), ('28', '40', 'PB4'),
        ('29', '41', 'PB5'), ('30', '42', 'PB6'), ('31', '43', 'PB7'), ('32', '45', 'PB8'),
        ('33', '46', 'PB9'), ('34', '3', 'PC14'), ('35', '4', 'PC15')]
for jp, up, nm in GPIO:
    NETS.setdefault(nm, []).extend(['J2.%s' % jp, 'U1.%s' % up])

POWER = {'VIN': 'Power', '+3V3': 'Power'}
GROUND = {'GND': 'Ground'}

# ---------------------------------------------------------------- 约束参数
TIP_PIN_MIN = 12      # 桩尖到其它引脚的最小距离
TIP_TIP_MIN = 20      # 桩尖到已占用桩尖的最小距离（网络符号占地）
L_ALT = (20, 40)      # 同列/行内交替桩长

# ---------------------------------------------------------------- 引脚索引
# pin[des][num] = {'x':..,'y':..}
ALL_PINS = {}         # (des,num) -> (x,y)
for des, pm in pins.items():
    for num, p in pm.items():
        ALL_PINS[(des, num)] = (p['x'], p['y'])

PIN_POINTS = set(ALL_PINS.values())
DES_ORDER = ['U1', 'U2', 'J1', 'J2', 'J3', 'SW1', 'D1', 'D2',
             'R1', 'R2', 'R3', 'R4', 'C1', 'C2', 'C3', 'C4', 'C5', 'C6', 'C7', 'C8', 'Y1']


def lines_of(des):
    """把一个器件的引脚分成竖直列（同 x）和水平行（同 y）。"""
    pm = pins[des]
    cols, rows = {}, {}
    for num, p in pm.items():
        cols.setdefault(p['x'], []).append(num)
        rows.setdefault(p['y'], []).append(num)
    vlines = [sorted(v, key=lambda n: pins[des][n]['y']) for k, v in cols.items() if len(v) >= 2]
    hlines = [sorted(v, key=lambda n: pins[des][n]['x']) for k, v in rows.items() if len(v) >= 2]
    return vlines, hlines


def direction_for(des, num):
    """返回候选方向列表（朝外优先）。方向用 (dx,dy) 单位向量表示。"""
    p = pins[des][num]
    cx, cy = placed[des]['x'], placed[des]['y']
    vlines, hlines = lines_of(des)
    on_v = any(num in ln for ln in vlines)
    on_h = any(num in ln for ln in hlines)
    if on_v and not on_h:                      # 竖直列 → 水平桩
        dx = p['x'] - cx
        first = (-1, 0) if dx < 0 else (1, 0)
    elif on_h and not on_v:                    # 水平行 → 竖直桩
        dy = p['y'] - cy
        first = (0, 1) if dy > 0 else (0, -1)
    elif on_v and on_h:                        # 2x2（SW1）：优先水平
        dx = p['x'] - cx
        first = (-1, 0) if dx < 0 else (1, 0)
    else:                                      # 孤立引脚：四向，朝外优先
        dx, dy = p['x'] - cx, p['y'] - cy
        if abs(dx) >= abs(dy):
            first = (-1, 0) if dx < 0 else (1, 0)
        else:
            first = (0, 1) if dy > 0 else (0, -1)
    order = [first]
    for d in [(-1, 0), (1, 0), (0, 1), (0, -1)]:
        if d != first:
            order.append(d)
    return order


def path_clear(px, py, tx, ty):
    """桩路 (pin→tip) 上不得有其它引脚；桩尖本身也不能压在别的引脚上。"""
    if (tx, ty) in PIN_POINTS:
        return False
    if px == tx:                                  # 竖直
        lo, hi = min(py, ty), max(py, ty)
        for (qx, qy) in PIN_POINTS:
            if qx == px and lo < qy < hi:
                return False
    elif py == ty:                                # 水平
        lo, hi = min(px, tx), max(px, tx)
        for (qx, qy) in PIN_POINTS:
            if qy == py and lo < qx < hi:
                return False
    else:
        return False                              # 本生成器只画正交桩
    return True


def far_enough(tx, ty):
    for (qx, qy) in PIN_POINTS:
        if abs(qx - tx) + abs(qy - ty) < TIP_PIN_MIN and not (qx == tx and qy == ty):
            # 曼哈顿距离太近 → 必不满足欧氏 ≥12（保守判定）
            if (qx - tx) ** 2 + (qy - ty) ** 2 < TIP_PIN_MIN ** 2:
                return False
    return True


# ---------------------------------------------------------------- 生成连接
# 每器件每列/行：已接引脚按坐标排序，桩长 20/40 交替
conn_targets = []          # [(net, des, num)]
for net, refs in NETS.items():
    for ref in refs:
        r, n = ref.split('.')
        if r not in placed or str(n) not in pins.get(r, {}):
            print('SKIP missing', ref)
            continue
        conn_targets.append((net, r, n))

by_des = {}
for net, des, num in conn_targets:
    by_des.setdefault(des, []).append((net, num))

base_len = {}               # (des,num) -> 交替桩长
for des in DES_ORDER:
    if des not in by_des:
        continue
    vlines, hlines = lines_of(des)
    used = {n for _, n in by_des[des]}
    for ln in vlines + hlines:
        seq = [n for n in ln if n in used]
        for i, n in enumerate(seq):
            base_len[(des, n)] = L_ALT[i % 2]

# 按器件、按列/行、按坐标顺序分配，保证交替生效
assigned_tips = []
CONNS = []
failed = []
for des in DES_ORDER:
    if des not in by_des:
        continue
    vlines, hlines = lines_of(des)
    used = {n for _, n in by_des[des]}
    net_of = {n: net for net, n in by_des[des]}
    # 先处理成列/行（有序），再处理孤立引脚
    groups = []
    for ln in vlines:
        groups.append([n for n in ln if n in used])
    for ln in hlines:
        groups.append([n for n in ln if n in used and not any(n in g for g in groups)])
    grouped = set(n for g in groups for n in g)
    leftovers = [n for n in used if n not in grouped]
    if leftovers:
        groups.append(sorted(leftovers, key=lambda n: (pins[des][n]['y'], pins[des][n]['x'])))
    for g in groups:
        for num in g:
            net = net_of[num]
            p = pins[des][num]
            px, py = p['x'], p['y']
            dirs = direction_for(des, num)
            base = base_len[(des, num)]
            other = L_ALT[1] if base == L_ALT[0] else L_ALT[0]
            cands = []
            for d in dirs:
                seen = set()
                for L in (base, other, 30, 50, 60, 20, 40, 15, 25, 35, 45, 55, 10):
                    if L in seen:
                        continue
                    seen.add(L)
                    cands.append((d, L))
            chosen = None
            for d, L in cands:
                tx, ty = px + d[0] * L, py + d[1] * L
                if not path_clear(px, py, tx, ty):
                    continue
                if not far_enough(tx, ty):
                    continue
                if any((tx - ax) ** 2 + (ty - ay) ** 2 < TIP_TIP_MIN ** 2
                       for ax, ay in assigned_tips):
                    continue
                chosen = (d, L, tx, ty)
                break
            if not chosen:
                failed.append((net, des, num, px, py))
                continue
            _, L, tx, ty = chosen
            assigned_tips.append((tx, ty))
            if net in POWER:
                kind, ident = 'flag', POWER[net]
            elif net in GROUND:
                kind, ident = 'flag', GROUND[net]
            else:
                kind, ident = 'port', 'BI'
            CONNS.append({'net': net, 'kind': kind, 'ident': ident,
                          'line': [[px, py, tx, ty]], 'tip': [tx, ty],
                          'ref': '%s.%s' % (des, num)})

print('CONNS total =', len(CONNS), '| failed =', len(failed))
for f in failed:
    print('   FAILED', f)

# ---------------------------------------------------------------- 自校验
errs = []
tips = [(c['tip'][0], c['tip'][1], c['ref'], c['net']) for c in CONNS]
for i in range(len(tips)):
    for j in range(i + 1, len(tips)):
        if (tips[i][0] - tips[j][0]) ** 2 + (tips[i][1] - tips[j][1]) ** 2 < TIP_TIP_MIN ** 2:
            errs.append('tip-tip %s/%s %s/%s' % (tips[i][2], tips[j][2], tips[i][3], tips[j][3]))
for c in CONNS:
    x1, y1, x2, y2 = c['line'][0]
    if not path_clear(x1, y1, x2, y2):
        errs.append('path %s' % c['ref'])
    if not far_enough(x2, y2):
        errs.append('tip-pin %s' % c['ref'])
print('self-check errors =', len(errs))
for e in errs[:20]:
    print('   ', e)

# ---------------------------------------------------------------- 输出 JS
TMPL = '''
let byNet = {};
for (const c of CONNS) {
  try {
    const w = await eda.sch_PrimitiveWire.create(c.line, c.net);
    if (!w) { (byNet[c.net] = byNet[c.net] || {ok:0, fail:0}).fail++; continue; }
    let f;
    if (c.kind === 'flag') {
      f = await eda.sch_PrimitiveComponent.createNetFlag(c.ident, c.net, c.tip[0], c.tip[1]);
    } else {
      f = await eda.sch_PrimitiveComponent.createNetPort('BI', c.net, c.tip[0], c.tip[1]);
    }
    if (!f) { (byNet[c.net] = byNet[c.net] || {ok:0, fail:0}).fail++; continue; }
    (byNet[c.net] = byNet[c.net] || {ok:0, fail:0}).ok++;
  } catch(e) { (byNet[c.net] = byNet[c.net] || {ok:0, fail:0}).fail++; }
}
return byNet;
'''
js = ['const CONNS = ' + json.dumps(CONNS, ensure_ascii=False) + ';', TMPL]
open(os.path.join(HERE, 'wire_all2.js'), 'w', encoding='utf-8').write('\n'.join(js))

BATCH = 10
nb = (len(CONNS) + BATCH - 1) // BATCH
for i in range(nb):
    chunk = CONNS[i * BATCH:(i + 1) * BATCH]
    fjs = ['const CONNS = ' + json.dumps(chunk, ensure_ascii=False) + ';', TMPL]
    open(os.path.join(HERE, 'w2_b%d.js' % i), 'w', encoding='utf-8').write('\n'.join(fjs))
json.dump(CONNS, open(os.path.join(HERE, 'conns_expected2.json'), 'w', encoding='utf-8'),
          ensure_ascii=False, indent=0)
print('written -> wire_all2.js + w2_b0..b%d.js' % (nb - 1))
