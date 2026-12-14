# -*- coding: utf-8 -*-
"""STM32 最小系统接线。远距离一律用同名标签（label），不画物理长线。"""
import json, os, sys, time, urllib.request

P = 'http://127.0.0.1:49720'
I = '70c85d4f'
OP = urllib.request.build_opener(urllib.request.ProxyHandler({}))
HERE = os.path.dirname(os.path.abspath(__file__))


def post(c, p=None, t=300):
    b = json.dumps({'cmd': c, 'params': p or {}, 'instanceId': I}).encode()
    return json.loads(OP.open(urllib.request.Request(
        P + '/command', data=b,
        headers={'Content-Type': 'application/json'}), timeout=t).read())


def ack():
    try:
        post('write.acknowledge', {'instanceId': I})
    except Exception:
        pass


# ---------- 接线表：net -> [引脚...] ----------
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

# 排针 GPIO：J2 脚 -> U1 引脚（走同名标签）
GPIO = [
    ('3', '10', 'PA0'), ('4', '11', 'PA1'), ('5', '12', 'PA2'), ('6', '13', 'PA3'),
    ('7', '14', 'PA4'), ('8', '15', 'PA5'), ('9', '16', 'PA6'), ('10', '17', 'PA7'),
    ('11', '18', 'PB0'), ('12', '19', 'PB1'), ('13', '21', 'PB10'), ('14', '22', 'PB11'),
    ('15', '25', 'PB12'), ('16', '26', 'PB13'), ('17', '27', 'PB14'), ('18', '28', 'PB15'),
    ('19', '29', 'PA8'), ('20', '30', 'PA9'), ('23', '31', 'PA10'), ('24', '32', 'PA11'),
    ('25', '33', 'PA12'), ('26', '38', 'PA15'), ('27', '39', 'PB3'), ('28', '40', 'PB4'),
    ('29', '41', 'PB5'), ('30', '42', 'PB6'), ('31', '43', 'PB7'), ('32', '45', 'PB8'),
    ('33', '46', 'PB9'), ('34', '3', 'PC14'), ('35', '4', 'PC15'),
    ('36', '2', 'PC13_TAMP'),
]
for jp, up, nm in GPIO:
    NETS.setdefault(nm, []).extend(['J2.%s' % jp, 'U1.%s' % up])


def build_items(sel=None):
    items = []
    for net, pins in NETS.items():
        if sel and net not in sel:
            continue
        for p in pins:
            items.append({'type': 'label', 'pin': p, 'net': net})
    return items


def run(batch_name, nets_sel, chunk=8):
    items = build_items(nets_sel)
    print('\n===== %s  %d 项 =====' % (batch_name, len(items)), flush=True)
    tot_ok = tot_fail = 0
    failed_items = []
    for i in range(0, len(items), chunk):
        part = items[i:i + chunk]
        ack()
        try:
            r = post('schematic.batchWire', {'items': part, 'continueOnError': True}, t=90)
        except Exception as e:
            print('  批%d EXC %s' % (i // chunk, str(e)[:90]), flush=True)
            failed_items.extend(part)
            continue
        d = r.get('data') or {}
        if not r.get('ok'):
            print('  批%d [FAIL] %s' % (i // chunk, json.dumps(r.get('error'), ensure_ascii=False)[:200]), flush=True)
            failed_items.extend(part)
            continue
        o = f = 0
        for it in (d.get('items') or []):
            if it.get('ok'):
                o += 1
            else:
                f += 1
                failed_items.append(it.get('item'))
                if f <= 6:
                    print('    ERR %s -> %s' % (json.dumps(it.get('item'), ensure_ascii=False)[:55],
                                                json.dumps(it.get('error'), ensure_ascii=False)[:130]), flush=True)
        tot_ok += o
        tot_fail += f
        print('  批%d ok=%d fail=%d' % (i // chunk, o, f), flush=True)
        time.sleep(0.5)
    print('  ---- 合计 ok=%d fail=%d ----' % (tot_ok, tot_fail))
    if failed_items:
        json.dump(failed_items, open(os.path.join(HERE, 'failed_%s.json' % batch_name),
                                     'w', encoding='utf-8'), ensure_ascii=False, indent=1)
        print('  失败项已存 failed_%s.json' % batch_name)


if __name__ == '__main__':
    which = sys.argv[1] if len(sys.argv) > 1 else 'all'
    if which in ('all', 'pwr'):
        run('电源/地', ['VIN', '+3V3', 'GND'])
    if which in ('all', 'sig'):
        run('复位/BOOT/时钟/SWD/LED', ['NRST', 'BOOT0', 'OSC_IN', 'OSC_OUT',
                                    'SWDIO', 'SWCLK', 'LED_PWR', 'LED_USER', 'PC13'])
    if which in ('all', 'gpio'):
        run('排针 GPIO', [nm for _, _, nm in GPIO])
