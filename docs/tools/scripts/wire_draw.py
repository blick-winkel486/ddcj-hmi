# -*- coding: utf-8 -*-
"""
兜底接线：drawWire 从引脚朝【器件外侧】画短桩并直接命名网络。
（labelWire/batchWire 在引脚密集器件上会卡死写队列，本脚本是验证过的兜底路线）

方向判定：引脚相对器件原点的主轴方向 → 短桩朝外伸 L，绝不戳穿本体。
"""
import json, os, sys, time, urllib.request

P = 'http://127.0.0.1:49720'
I = '70c85d4f'
OP = urllib.request.build_opener(urllib.request.ProxyHandler({}))
HERE = os.path.dirname(os.path.abspath(__file__))
L = 40          # 短桩长度（公开坐标单位 10mil）


def post(c, p=None, t=60):
    b = json.dumps({'cmd': c, 'params': p or {}, 'instanceId': I}).encode()
    return json.loads(OP.open(urllib.request.Request(
        P + '/command', data=b,
        headers={'Content-Type': 'application/json'}), timeout=t).read())


def ack():
    try:
        post('write.acknowledge', {'instanceId': I}, t=20)
    except Exception:
        pass


placed = json.load(open(os.path.join(HERE, 'stm32_placed.json'), encoding='utf-8'))
pins = json.load(open(os.path.join(HERE, 'stm32_pins.json'), encoding='utf-8'))

# 网络表（与 wire_stm32.py 一致）
NETS = {
    'VIN':   ['J3.1', 'U2.3', 'C7.1'],
    '+3V3':  ['U2.2', 'U2.4', 'C8.1', 'U1.9', 'U1.24', 'U1.36', 'U1.48',
              'C4.1', 'C5.1', 'C6.1', 'R1.1', 'J1.1', 'R3.1', 'J2.1', 'J2.22'],
    'GND':   ['J3.2', 'U2.1', 'C7.2', 'C8.2', 'U1.8', 'U1.23', 'U1.35', 'U1.47',
              'C4.2', 'C5.2', 'C6.2', 'C1.2', 'C2.2', 'C3.2',
              'SW1.3', 'SW1.4', 'R2.2', 'J1.4', 'D1.2', 'D2.2', 'U1.20',
              'J2.2', 'J2.21', 'J2.40', 'J2.39'],
    'NRST':  ['U1.7', 'R1.2', 'C3.1', 'SW1.1', 'SW1.2', 'J2.37'],
    'BOOT0': ['U1.44', 'R2.1', 'J2.38'],
    'OSC_IN':  ['Y1.1', 'U1.5', 'C1.1'],
    'OSC_OUT': ['Y1.2', 'U1.6', 'C2.1'],
    'SWDIO': ['J1.2', 'U1.34'],
    'SWCLK': ['J1.3', 'U1.37'],
    'LED_PWR':  ['R3.2', 'D1.1'],
    'LED_USER': ['R4.2', 'D2.1'],
    'PC13': ['U1.2', 'R4.1'],
}
GPIO = [('3','10','PA0'),('4','11','PA1'),('5','12','PA2'),('6','13','PA3'),
        ('7','14','PA4'),('8','15','PA5'),('9','16','PA6'),('10','17','PA7'),
        ('11','18','PB0'),('12','19','PB1'),('13','21','PB10'),('14','22','PB11'),
        ('15','25','PB12'),('16','26','PB13'),('17','27','PB14'),('18','28','PB15'),
        ('19','29','PA8'),('20','30','PA9'),('23','31','PA10'),('24','32','PA11'),
        ('25','33','PA12'),('26','38','PA15'),('27','39','PB3'),('28','40','PB4'),
        ('29','41','PB5'),('30','42','PB6'),('31','43','PB7'),('32','45','PB8'),
        ('33','46','PB9'),('34','3','PC14'),('35','4','PC15'),('36','2','PC13_TAMP')]
for jp, up, nm in GPIO:
    NETS.setdefault(nm, []).extend(['J2.%s' % jp, 'U1.%s' % up])


def stub(pinref):
    """返回 [[px,py],[ex,ey]] 短桩两端点"""
    ref, num = pinref.split('.')
    comp = placed[ref]
    p = pins[ref][num]
    px, py = p['x'], p['y']
    dx, dy = px - comp['x'], py - comp['y']
    if abs(dx) >= abs(dy):
        s = 1 if dx >= 0 else -1
        ex, ey = px + s * L, py
    else:
        s = 1 if dy >= 0 else -1
        ex, ey = px, py + s * L
    return [[px, py], [int(ex), int(ey)]]


def main():
    order = sys.argv[1] if len(sys.argv) > 1 else 'all'
    groups = {'pwr': ['VIN', '+3V3', 'GND'],
              'sig': ['NRST', 'BOOT0', 'OSC_IN', 'OSC_OUT', 'SWDIO', 'SWCLK',
                      'LED_PWR', 'LED_USER', 'PC13'],
              'gpio': [nm for _, _, nm in GPIO]}
    todo = sum((groups[k] for k in (['pwr', 'sig', 'gpio'] if order == 'all' else [order])), [])
    ok = fail = 0
    for net in todo:
        for pinref in NETS[net]:
            pts = stub(pinref)
            ack()
            try:
                r = post('schematic.drawWire', {'points': pts, 'net': net}, t=60)
            except Exception as e:
                print('  EXC %s %s' % (pinref, str(e)[:50]), flush=True)
                fail += 1
                continue
            if r.get('ok'):
                ok += 1
            else:
                fail += 1
                print('  ERR %-8s %s -> %s' % (pinref, net,
                      json.dumps(r.get('error'), ensure_ascii=False)[:120]), flush=True)
        print('%-10s ok=%d fail=%d' % (net, ok, fail), flush=True)
    print('\n合计 ok=%d fail=%d' % (ok, fail))


if __name__ == '__main__':
    main()
