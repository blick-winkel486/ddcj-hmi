# -*- coding: utf-8 -*-
"""
Board2 · STM32F103C8T6 最小系统板 —— 接线 + 模块框 + 标注（路线 B）

设计依据：
  · 物料沿用项目既有清单 stm32_placed.json / wire_final.py，不新增器件；
  · U1 符号经实测与 STM32F103 LQFP48 标准引脚完全一致（1 VBAT / 2 PC13 /
    5-6 OSC / 7 NRST / 8 VSSA / 9 VDDA / 34 PA13 / 37 PA14 / 44 BOOT0）；
  · 相对旧版的关键改进：U1.20 (PB2/BOOT1) 改接 GND —— BOOT1 在复位时被采样，
    悬空会导致启动模式不确定；这是标准最小系统的做法。

接线策略：每个引脚沿远离本体方向引短桩并写网名，同名归并；不同网络的桩
几何不重合（前置几何自校验）。
"""
import json, os, sys, time, urllib.request

URL = "http://127.0.0.1:49620/execute"
HERE = os.path.dirname(os.path.abspath(__file__))
PAGE = "390cac6ce8202abf"
STUB = {"U1": 45, "J2": 45}
STUB_DEF = 30
BATCH = 20

NETLIST = [
    # ---------- A 电源输入与稳压 ----------
    ('J3', '1', 'VIN'), ('J3', '2', 'GND'),
    ('C7', '1', 'VIN'), ('C7', '2', 'GND'),
    ('U2', '3', 'VIN'), ('U2', '1', 'GND'),
    ('U2', '2', '+3V3'), ('U2', '4', '+3V3'),
    ('C8', '1', '+3V3'), ('C8', '2', 'GND'),

    # ---------- B 8MHz 主时钟 ----------
    ('Y1', '1', 'OSC_IN'), ('Y1', '2', 'OSC_OUT'),
    ('C1', '1', 'OSC_IN'), ('C1', '2', 'GND'),
    ('C2', '1', 'OSC_OUT'), ('C2', '2', 'GND'),
    ('U1', '5', 'OSC_IN'), ('U1', '6', 'OSC_OUT'),

    # ---------- C 复位与启动模式 ----------
    ('R1', '1', '+3V3'), ('R1', '2', 'NRST'),
    ('C3', '1', 'NRST'), ('C3', '2', 'GND'),
    ('SW1', '1', 'NRST'), ('SW1', '2', 'NRST'),
    ('SW1', '3', 'GND'), ('SW1', '4', 'GND'),
    ('U1', '7', 'NRST'),
    ('R2', '1', 'BOOT0'), ('R2', '2', 'GND'),
    ('U1', '44', 'BOOT0'),

    # ---------- D SWD 调试口 ----------
    ('J1', '1', '+3V3'), ('J1', '2', 'SWDIO'),
    ('J1', '3', 'SWCLK'), ('J1', '4', 'GND'),
    ('U1', '34', 'SWDIO'), ('U1', '37', 'SWCLK'),

    # ---------- E 状态指示 ----------
    ('R3', '1', '+3V3'), ('R3', '2', 'LED_PWR'),
    ('D1', '1', 'LED_PWR'), ('D1', '2', 'GND'),
    ('R4', '1', 'PC13'), ('R4', '2', 'LED_USER'),
    ('D2', '1', 'LED_USER'), ('D2', '2', 'GND'),

    # ---------- F MCU 电源/地/去耦 ----------
    ('C4', '1', '+3V3'), ('C4', '2', 'GND'),
    ('C5', '1', '+3V3'), ('C5', '2', 'GND'),
    ('C6', '1', '+3V3'), ('C6', '2', 'GND'),
    ('U1', '1', '+3V3'),                      # VBAT 备份域
    ('U1', '8', 'GND'), ('U1', '9', '+3V3'),  # VSSA / VDDA
    ('U1', '23', 'GND'), ('U1', '24', '+3V3'),
    ('U1', '35', 'GND'), ('U1', '36', '+3V3'),
    ('U1', '47', 'GND'), ('U1', '48', '+3V3'),
    ('U1', '20', 'GND'),                      # PB2/BOOT1 固定低电平
    ('U1', '2', 'PC13'),

    # ---------- G 2x20 扩展排针 ----------
    ('J2', '1', '+3V3'), ('J2', '2', 'GND'),
    ('J2', '21', '+3V3'), ('J2', '22', '+3V3'),
    ('J2', '39', 'GND'), ('J2', '40', 'GND'),
    ('J2', '36', 'PC13'), ('J2', '37', 'NRST'), ('J2', '38', 'BOOT0'),
]

# (J2 引脚, U1 引脚, 网络名) —— 沿用既有 IO 分配表
GPIO = [
    ('3', '10', 'PA0'), ('4', '11', 'PA1'), ('5', '12', 'PA2'), ('6', '13', 'PA3'),
    ('7', '14', 'PA4'), ('8', '15', 'PA5'), ('9', '16', 'PA6'), ('10', '17', 'PA7'),
    ('11', '18', 'PB0'), ('12', '19', 'PB1'), ('13', '21', 'PB10'), ('14', '22', 'PB11'),
    ('15', '25', 'PB12'), ('16', '26', 'PB13'), ('17', '27', 'PB14'), ('18', '28', 'PB15'),
    ('19', '29', 'PA8'), ('20', '30', 'PA9'), ('23', '31', 'PA10'), ('24', '32', 'PA11'),
    ('25', '33', 'PA12'), ('26', '38', 'PA15'), ('27', '39', 'PB3'), ('28', '40', 'PB4'),
    ('29', '41', 'PB5'), ('30', '42', 'PB6'), ('31', '43', 'PB7'), ('32', '45', 'PB8'),
    ('33', '46', 'PB9'), ('34', '3', 'PC14'), ('35', '4', 'PC15'),
]
for jp, up, nm in GPIO:
    NETLIST.append(('J2', jp, nm))
    NETLIST.append(('U1', up, nm))

MODULES = [
    ('PWR',  ['J3', 'C7', 'U2', 'C8'],
     'A 电源输入与稳压', 'J3 5V 输入 → C7 滤波 → AMS1117-3.3 → C8，输出 +3V3'),
    ('OSC',  ['Y1', 'C1', 'C2'],
     'B 8MHz 主时钟', 'Y1 8MHz + 22pF×2 负载电容，接 PD0/PD1'),
    ('RST',  ['R1', 'C3', 'SW1', 'R2'],
     'C 复位与启动模式', 'NRST 10k 上拉 + 100nF 消抖；SW1 手复位；BOOT0 10k 下拉；PB2 接地=BOOT1=0'),
    ('LED',  ['R3', 'D1', 'R4', 'D2'],
     'E 状态指示', 'D1 电源指示常亮；D2 由 PC13 驱动'),
    ('MCU',  ['U1', 'C4', 'C5', 'C6'],
     'F MCU STM32F103C8T6', 'VDDA/VDD×3 去耦 100nF×3；VBAT 接 +3V3；VSSA/VSS 接地'),
    ('GPIO', ['J2'],
     'G 2x20 扩展排针', 'PA/PB/PC 全引出；1/21/22 +3V3，2/39/40 GND，36 PC13，37 NRST，38 BOOT0'),
    ('SWD',  ['J1'],
     'D SWD 调试口', 'PA13/SWDIO、PA14/SWCLK，带 3V3 与 GND'),
]


def run(code, timeout=90):
    body = json.dumps({"code": code}).encode("utf-8")
    req = urllib.request.Request(URL, data=body, headers={"Content-Type": "application/json"})
    try:
        raw = urllib.request.urlopen(req, timeout=timeout).read().decode("utf-8")
        return json.loads(raw)
    except Exception as e:
        return {"EXC": str(e)[:200]}


def build_segs(pins_by_des):
    """每根桩必须【垂直于引脚所在的列/行】离开器件。

    血泪教训（2026-10-23 Board2）：U1/J2 的引脚沿同一条竖线排成一列，
    若按"相对器件中心"判断方向，短桩会顺着这一列延伸，与相邻桩共线，
    EDA 会把它们连成一整条 wire 并只保留一个网名 —— 隐性短路、DRC 不报。
    """
    out, missing = [], []
    for des, pnum, net in NETLIST:
        comp = pins_by_des.get(des)
        if not comp:
            missing.append((des, pnum, 'no comp')); continue
        pin = next((p for p in comp['pins'] if str(p['num']) == str(pnum)), None)
        if not pin:
            missing.append((des, pnum, 'no pin')); continue
        cx, cy = comp['x'], comp['y']
        px, py = pin['x'], pin['y']
        L = STUB.get(des, STUB_DEF)
        xs = sorted({p['x'] for p in comp['pins']})
        ys = sorted({p['y'] for p in comp['pins']})
        if len(xs) == 1:                       # 单列器件 → 一律水平出
            d = 'l' if px <= cx else 'r'
        elif len(ys) == 1:                     # 单行器件 → 左右两端
            d = 'l' if px == xs[0] else 'r'
        elif px == xs[0]:
            d = 'l'
        elif px == xs[-1]:
            d = 'r'
        elif py == ys[0]:
            d = 'u'
        elif py == ys[-1]:
            d = 'd'
        else:
            d = 'r' if px >= cx else 'l'
        if d == 'l':
            seg = (px, py, px - L, py)
        elif d == 'r':
            seg = (px, py, px + L, py)
        elif d == 'u':
            seg = (px, py, px, py - L)
        else:
            seg = (px, py, px, py + L)
        out.append(seg + (net,))
    return out, missing


def bbox(pins_by_des, des_list):
    xs, ys = [], []
    for d in des_list:
        c = pins_by_des.get(d)
        if not c: continue
        xs.append(c['x']); ys.append(c['y'])
        for p in c['pins']:
            xs.append(p['x']); ys.append(p['y'])
    return min(xs), min(ys), max(xs), max(ys)


def main():
    pins = {x['des']: x for x in json.load(open(os.path.join(HERE, 'b2_pins.json'), encoding='utf-8'))}

    # ---- 1. 几何自校验：不同网络不得共用同一条桩路径 ----
    segs, missing = build_segs(pins)
    print('stubs:', len(segs), 'missing:', missing)
    if missing:
        print('!! netlist 与实物不符'); return 1
    by_path, bad = {}, []
    for (x1, y1, x2, y2, net) in segs:
        key = (min(x1, x2), min(y1, y2), max(x1, x2), max(y1, y2))
        if key in by_path and by_path[key] != net:
            bad.append((key, by_path[key], net))
        by_path[key] = net
    if bad:
        print('!! 跨网重叠:', bad); return 1
    print('geometry ok, unique paths:', len(by_path))

    # ---- 2. 建线（分批 + 重试） ----
    ok_total, failed = 0, []
    for i in range(0, len(segs), BATCH):
        chunk = segs[i:i + BATCH]
        code = """
const S = %s;
let ok = 0; const bad = [];
for (const [x1, y1, x2, y2, net] of S) {
  let done = false;
  for (let a = 0; a < 3 && !done; a++) {
    try { const w = await eda.sch_PrimitiveWire.create([[x1, y1, x2, y2]], net); if (w) { ok++; done = true; } } catch (e) {}
  }
  if (!done) bad.push(net);
}
return {ok, bad};
""" % json.dumps([[a, b, c, d, n] for (a, b, c, d, n) in chunk])
        t0 = time.time()
        r = run(code)
        if not r.get('success'):
            print('BATCH FAIL', i, json.dumps(r, ensure_ascii=False)[:200]); return 1
        res = r.get('result') or {}
        ok_total += res.get('ok', 0)
        failed += res.get('bad', [])
        print('  batch %3d: ok %d (%.1fs)' % (i, res.get('ok', 0), time.time() - t0))
        time.sleep(0.5)
    print('wires ok:', ok_total, '/', len(segs), 'failed:', failed[:8])
    run('await eda.sch_Document.save(); return 1;')

    # ---- 3. 模块框 + 标注 ----
    frames, texts = [], []
    for mod, devs, title, note in MODULES:
        x1, y1, x2, y2 = bbox(pins, devs)
        bx1, by1 = x1 - 45, y1 - 50
        bx2, by2 = x2 + 45, y2 + 40
        w = max(bx2 - bx1, len(title) * 16 + 60)
        frames.append([bx1, by1, w, by2 - by1])
        texts.append([bx1 + 8, by1 + 24, title, 24, True, '#12315E'])
        texts.append([bx1 + 8, by2 - 14, note, 11, False, '#5A6472'])
    r = run("""
const F = %s;
const out = [];
for (const [x, y, w, h] of F) {
  try { out.push(!!(await eda.sch_PrimitiveRectangle.create(x, y + h, w, h, 0, 0, '#B9C2CE', null, 1, 1))); }
  catch (e) { out.push('ERR'); }
}
return out;
""" % json.dumps(frames))
    print('frames:', json.dumps(r.get('result'), ensure_ascii=False)[:200])

    # 文本需 EDA 在前台（已知：后台时 create 静默返回 null）
    os.system('python "%s"' % os.path.join(HERE, '_front.py'))
    time.sleep(1.0)
    tok = 0
    for i in range(0, len(texts), 4):
        chunk = texts[i:i + 4]
        r = run("""
const T = %s;
let ok = 0; const bad = [];
for (const [x, y, s, fs, bold, color] of T) {
  let t = null;
  for (let a = 0; a < 3 && !t; a++) { try { t = await eda.sch_PrimitiveText.create(x, y, s); } catch (e) { t = null; } }
  if (!t) { bad.push(s.slice(0, 12)); continue; }
  try { t.setState_FontSize(fs); t.setState_Bold(!!bold); t.setState_TextColor(color); await t.done(); } catch (e) {}
  ok++;
}
return {ok, bad};
""" % json.dumps(chunk))
        res = r.get('result') or {}
        tok += res.get('ok', 0)
        if res.get('bad'):
            print('  text BAD', res['bad'])
        time.sleep(0.9)
    print('texts:', tok, '/', len(texts))

    run('await eda.sch_Document.save(); return 1;')
    time.sleep(1.0)
    for k in range(3):
        r = run("return await eda.sch_Drc.check(true,false,true);", timeout=120)
        print('drc[%d]:' % k, json.dumps(r.get('result'), ensure_ascii=False)[:400])
        time.sleep(1.5)
    return 0


if __name__ == '__main__':
    sys.exit(main())
