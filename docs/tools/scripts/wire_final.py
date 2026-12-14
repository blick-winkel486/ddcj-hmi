# -*- coding: utf-8 -*-
"""
Board2 STM32 最小系统接线（v3 整理版 2026-10-22）。

相对 v2 的改进（解决"标签压引脚、很乱"）：
  · stub 加长到 60（U2=40），网络标签离引脚更远；
  · 改用 schematic.placeNetLabel 在【短桩末端】放标签，并按引脚朝向设置 rotation
    （左侧引脚 180=文字朝左、右侧 0=朝右），文字朝外不再压向器件/引脚名；
  · 不再用 setWireNet（其自动标签落在导线中点、rotation=null，会压引脚）。

平台已知行为（实测）：
  · drawWire 必 partial（误报，线实际画上），会触发 3 分钟写保护 → 每条后必须 write.acknowledge；
  · 同名 net 的第二条 drawWire 画不出，故一律 drawWire 不带 net 画裸线，再 placeNetLabel 命名；
  · placeNetLabel 可靠附着点是短桩末端；force=True 允许同网络多引脚各放一个标签。

修正版 NETS 勘误：
  1) U1.20 (VBAT) → +3V3（备份域供电，原误入 GND）
  2) PC13 合并（U1.2+R4.1+J2.36 同属 PC13）
"""
import json, os, sys, time, urllib.request
from collections import Counter

P = 'http://127.0.0.1:49720'
I = '84e6216c'
OP = urllib.request.build_opener(urllib.request.ProxyHandler({}))
HERE = os.path.dirname(os.path.abspath(__file__))
L_DEFAULT = 60
L_SPECIAL = {'U2': 40}


def post(c, p=None, t=90):
    b = json.dumps({'cmd': c, 'params': p or {}, 'instanceId': I}).encode()
    try:
        return json.loads(OP.open(urllib.request.Request(
            P + '/command', data=b, headers={'Content-Type': 'application/json'}), timeout=t).read())
    except Exception as e:
        return {'ok': False, 'error': {'message': 'EXC:' + str(e)[:60]}, 'data': {}}


def ack():
    post('write.acknowledge', {'instanceId': I}, t=20)


placed = json.load(open(os.path.join(HERE, 'stm32_placed.json'), encoding='utf-8'))
pins = json.load(open(os.path.join(HERE, 'stm32_pins.json'), encoding='utf-8'))

NETS = {
    'VIN':   ['J3.1', 'U2.3', 'C7.1'],
    '+3V3':  ['U2.2', 'U2.4', 'C8.1',
              'U1.9', 'U1.24', 'U1.36', 'U1.48', 'U1.20',
              'C4.1', 'C5.1', 'C6.1', 'R1.1', 'J1.1', 'R3.1', 'J2.1', 'J2.22'],
    'GND':   ['J3.2', 'U2.1', 'C7.2', 'C8.2',
              'U1.8', 'U1.23', 'U1.35', 'U1.47',
              'C4.2', 'C5.2', 'C6.2', 'C1.2', 'C2.2', 'C3.2',
              'SW1.3', 'SW1.4', 'R2.2', 'J1.4', 'D1.2', 'D2.2',
              'J2.2', 'J2.21', 'J2.39', 'J2.40'],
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


def geom(ref, num):
    """返回 stub 两点 + 标签朝向 rotation（左=180 右=0 上=90 下=270）。"""
    comp = placed[ref]
    p = pins[ref][str(num)]
    px, py = p['x'], p['y']
    cx, cy = comp['x'], comp['y']
    dx, dy = px - cx, py - cy
    L = L_SPECIAL.get(ref, L_DEFAULT)
    if abs(dx) >= abs(dy):
        if dx >= 0:
            return [[px, py], [int(px + L), py]], 0
        return [[px, py], [int(px - L), py]], 180
    else:
        if dy >= 0:
            return [[px, py], [px, int(py + L)]], 90
        return [[px, py], [px, int(py - L)]], 270


def one(net, pinref):
    ref, num = pinref.split('.')
    if ref not in placed or str(num) not in pins.get(ref, {}):
        return ('skip', pinref)
    pts, rot = geom(ref, num)
    r = post('schematic.drawWire', {'points': pts})
    ack()
    data = r.get('data') or {}
    ids = data.get('primitiveIds') or []
    if not ids:
        cause = (r.get('error') or {}).get('cause') or {}
        ids = (cause.get('result') or {}).get('primitiveIds') or []
    if not ids:
        return ('nopid', pinref)
    ax, ay = pts[1]
    r2 = post('schematic.placeNetLabel',
              {'net': net, 'x': int(ax), 'y': int(ay), 'rotation': int(rot), 'force': True})
    d2 = r2.get('data') or {}
    cause2 = (r2.get('error') or {}).get('cause') or {}
    attached = d2.get('attached', cause2.get('attached'))
    if attached is True:
        return ('ok', pinref)
    if attached is False:
        return ('float', pinref)
    if r2.get('ok') and (d2.get('primitiveId') or cause2.get('primitiveId')):
        return ('ok', pinref)
    return ('lblfail', pinref)


def clean():
    ack()
    w = post('schematic.listWires').get('data') or []
    ids = [x['primitiveId'] for x in w if x.get('primitiveId')]
    if not ids:
        print('无残留线')
        return
    for i in range(0, len(ids), 10):
        post('schematic.delete', {'primitiveIds': ids[i:i + 10]}, t=180)
        ack()
    print('已清理 %d 条线' % len(ids))


def run(nets):
    ok = fail = 0
    fails = []
    t0 = time.time()
    for net in nets:
        for pinref in NETS[net]:
            st, info = one(net, pinref)
            if st == 'ok':
                ok += 1
            else:
                fail += 1
                fails.append((st, pinref))
            if (ok + fail) % 10 == 0:
                print('  ... %d done (%.0fs)' % (ok + fail, time.time() - t0), flush=True)
        print('%-9s ok=%d fail=%d' % (net, ok, fail), flush=True)
    print('\n合计 ok=%d fail=%d 用时 %.0fs' % (ok, fail, time.time() - t0))
    if fails:
        print('FAILED:', fails)
    w = post('schematic.listWires').get('data') or []
    cnt = Counter((x.get('net') or 'None') for x in w)
    print('终态线数 %d；缺失网络：' % len(w), [n for n in nets if cnt.get(n, 0) == 0])


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else 'all'
    all_nets = ['VIN', '+3V3', 'GND', 'NRST', 'BOOT0', 'OSC_IN', 'OSC_OUT',
                'SWDIO', 'SWCLK', 'LED_PWR', 'LED_USER', 'PC13'] + [nm for _, _, nm in GPIO]
    if mode == 'clean':
        clean()
    elif mode == 'test':
        clean()
        run(['VIN', '+3V3'])
    elif mode == 'rest':
        rest = [n for n in all_nets if n not in ('VIN', '+3V3')]
        run(rest)
    elif mode == 'all':
        clean()
        run(all_nets)
    else:
        run([mode])


if __name__ == '__main__':
    main()
