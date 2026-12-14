# -*- coding: utf-8 -*-
"""生成 board2 STM32 全量接线 JS（Route B：每引脚短桩线 + 网络符号）。
电源/地 -> createNetFlag(Power/Ground)；信号 -> createNetPort('BI')。
同名网络符号全局合并为同一网络（已实测验证）。
"""
import json, os

HERE = os.path.dirname(os.path.abspath(__file__))
placed = json.load(open(os.path.join(HERE, 'stm32_placed.json'), encoding='utf-8'))
pins = json.load(open(os.path.join(HERE, 'stm32_pins.json'), encoding='utf-8'))

NETS = {
    'VIN':   ['J3.1', 'U2.3', 'C7.1'],
    '+3V3':  ['U2.2', 'U2.4', 'C8.1', 'U1.9', 'U1.24', 'U1.36', 'U1.48', 'U1.20',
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
GPIO = [('3','10','PA0'),('4','11','PA1'),('5','12','PA2'),('6','13','PA3'),
        ('7','14','PA4'),('8','15','PA5'),('9','16','PA6'),('10','17','PA7'),
        ('11','18','PB0'),('12','19','PB1'),('13','21','PB10'),('14','22','PB11'),
        ('15','25','PB12'),('16','26','PB13'),('17','27','PB14'),('18','28','PB15'),
        ('19','29','PA8'),('20','30','PA9'),('23','31','PA10'),('24','32','PA11'),
        ('25','33','PA12'),('26','38','PA15'),('27','39','PB3'),('28','40','PB4'),
        ('29','41','PB5'),('30','42','PB6'),('31','43','PB7'),('32','45','PB8'),
        ('33','46','PB9'),('34','3','PC14'),('35','4','PC15')]
for jp, up, nm in GPIO:
    NETS.setdefault(nm, []).extend(['J2.%s' % jp, 'U1.%s' % up])

# 网络类型分类
POWER = {'VIN': 'Power', '+3V3': 'Power'}
GROUND = {'GND': 'Ground'}

L_DEFAULT = 60
L_SPECIAL = {'U2': 40}

def geom(ref, num):
    comp = placed[ref]
    p = pins[ref][str(num)]
    px, py = p['x'], p['y']
    cx, cy = comp['x'], comp['y']
    dx, dy = px - cx, py - cy
    L = L_SPECIAL.get(ref, L_DEFAULT)
    if abs(dx) >= abs(dy):
        if dx >= 0:
            return [[px, py, px + L, py]]
        return [[px, py, px - L, py]]
    else:
        if dy >= 0:
            return [[px, py, px, py + L]]
        return [[px, py, px, py - L]]

CONNS = []
for net, refs in NETS.items():
    if net in POWER:
        kind, ident = 'flag', POWER[net]
    elif net in GROUND:
        kind, ident = 'flag', GROUND[net]
    else:
        kind, ident = 'port', 'BI'
    for ref in refs:
        r, n = ref.split('.')
        if r not in placed or str(n) not in pins.get(r, {}):
            print('SKIP missing', ref); continue
        line = geom(r, n)
        tip = [line[0][2], line[0][3]]
        CONNS.append({'net': net, 'kind': kind, 'ident': ident,
                      'line': line, 'tip': tip})

# 生成 JS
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
out = os.path.join(HERE, 'wire_all.js')
open(out, 'w', encoding='utf-8').write('\n'.join(js))

# 分批（每批 BATCH 条），避免单次 /execute 超时
BATCH = 12
nb = (len(CONNS) + BATCH - 1) // BATCH
for i in range(nb):
    chunk = CONNS[i*BATCH:(i+1)*BATCH]
    fjs = ['const CONNS = ' + json.dumps(chunk, ensure_ascii=False) + ';', TMPL]
    open(os.path.join(HERE, 'wire_b%d.js' % i), 'w', encoding='utf-8').write('\n'.join(fjs))
print('CONNS total =', len(CONNS), '| batches =', nb)
print('written -> wire_all.js + wire_b0..b%d.js' % (nb-1))
