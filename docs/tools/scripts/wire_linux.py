# -*- coding: utf-8 -*-
"""
Linux 显控底板 · 分模块接线（路线 B）

策略（依据 skill 实测结论）：
  每个引脚沿"远离器件本体"的方向引一段短桩，写入 net 名；
  同名 net 的导线段在 EDA 内自动归并为同一网络，无需物理相接、
  不需要 netflag/netport（用户明确要求不画网络端口）。
  不同网络的短桩几何上互不重叠 → 规避"同路径合并吞网名"的隐性短路。

可画范围（依据 需求确认文档 2.1 / 3.2-3.5 / 4）：
  M-PWR-IN 输入保护 / M-PWR 电源树 / M-RS485 非隔离 / M-USB / M-DBG
不画：PIR、LED、EEPROM、看门狗、PHY、RJ45、TF（文档明确 Linux 侧不做或无此器件）
"""
import json, os, sys, time, urllib.request

URL = "http://127.0.0.1:49620/execute"
HERE = os.path.dirname(os.path.abspath(__file__))
STUB = 12          # 短桩长度
BATCH = 40         # 每批创建的短桩数

# (器件, 引脚号, 网络名)
NETLIST = [
    # ---------------- M-PWR-IN 24V 输入与保护 ----------------
    ('J25', '1', '+24V_IN'), ('J25', '2', 'GND'),
    ('J25', '3', 'LCD_485+'), ('J25', '4', 'LCD_485-'),
    ('J25', '5', 'P4MDI_AP'), ('J25', '6', 'P4MDI_AN'),
    ('J25', '7', 'P4MDI_BP'), ('J25', '8', 'P4MDI_BN'),
    ('F1', '1', '+24V_IN'), ('F1', '2', '+24V_F'),
    ('D1', '1', '+24V_F'), ('D1', '2', 'GND'),          # K=+24V_F, A=GND (TVS)
    ('D2', '2', '+24V_F'), ('D2', '1', '+24V'),         # A=+24V_F, K=+24V (防反接)
    ('C1', '1', '+24V'), ('C1', '2', 'GND'),

    # ---------------- M-PWR 24V->5V->3V3 ----------------
    ('U1', '1', '+24V'), ('U1', '2', 'SW_5V'), ('U1', '3', 'GND'),
    ('U1', '4', '+5V'), ('U1', '5', 'GND'), ('U1', '6', 'GND'),
    ('L1', '1', 'SW_5V'), ('L1', '2', '+5V'),
    ('D7', '1', 'SW_5V'), ('D7', '2', 'GND'),           # 续流二极管
    ('C2', '1', '+5V'), ('C2', '2', 'GND'),
    ('U2', '1', 'GND'), ('U2', '2', 'SW_3V3'), ('U2', '3', '+5V'),
    ('U2', '4', 'FB_3V3'), ('U2', '5', '+5V'), ('U2', '6', 'VBST_3V3'),
    ('C4', '1', 'VBST_3V3'), ('C4', '2', 'SW_3V3'),     # 自举电容
    ('L2', '1', 'SW_3V3'), ('L2', '2', '+3V3'),
    ('C3', '1', '+3V3'), ('C3', '2', 'GND'),
    ('RFB1', '1', '+3V3'), ('RFB1', '2', 'FB_3V3'),
    ('RFB2', '1', 'FB_3V3'), ('RFB2', '2', 'GND'),

    # ---------------- M-RS485 3.3V 非隔离 ----------------
    ('U3', '1', 'RS485_RO'), ('U3', '2', 'RS485_DE'), ('U3', '3', 'RS485_DE'),
    ('U3', '4', 'RS485_DI'), ('U3', '5', 'GND'), ('U3', '6', 'RS485_A'),
    ('U3', '7', 'RS485_B'), ('U3', '8', '+3V3'),
    ('C9', '1', '+3V3'), ('C9', '2', 'GND'),
    ('RA1', '1', 'RS485_A'), ('RA1', '2', 'LCD_485+'),
    ('RB1', '1', 'RS485_B'), ('RB1', '2', 'LCD_485-'),
    ('D3', '1', 'LCD_485+'), ('D3', '2', 'LCD_485-'), ('D3', '3', 'GND'),
    ('RT1', '1', 'LCD_485+'), ('RT1', '2', 'TERM_A'),
    ('JP3', '1', 'TERM_A'), ('JP3', '2', 'LCD_485-'),
    ('RFS1', '1', '+3V3'), ('RFS1', '2', 'LCD_485+'),
    ('RFS2', '1', 'LCD_485-'), ('RFS2', '2', 'GND'),

    # ---------------- M-USB Host(A) + Debug(C) ----------------
    ('JUSB1', '1', '+5V'), ('JUSB1', '2', 'USBH_DM_CON'), ('JUSB1', '3', 'USBH_DP_CON'),
    ('JUSB1', '4', 'GND'), ('JUSB1', '5', 'GND'),
    ('U10', '1', 'USBH_DP_CON'), ('U10', '2', 'GND'), ('U10', '3', 'USBH_DM_CON'),
    ('U10', '4', 'USBH_DM_CON'), ('U10', '5', '+5V'), ('U10', '6', 'USBH_DP_CON'),
    ('RDP1', '1', 'USBH_DP_CON'), ('RDP1', '2', 'USBH_DP'),
    ('RDM1', '1', 'USBH_DM_CON'), ('RDM1', '2', 'USBH_DM'),
    ('JUSB2', 'A4B9', 'VBUS_C'), ('JUSB2', 'B4A9', 'VBUS_C'),
    ('JUSB2', 'A1B12', 'GND'), ('JUSB2', 'B1A12', 'GND'),
    ('JUSB2', 'A5', 'USB_CC1'), ('JUSB2', 'B5', 'USB_CC2'),
    ('JUSB2', 'A6', 'USBD_DP'), ('JUSB2', 'B6', 'USBD_DP'),
    ('JUSB2', 'A7', 'USBD_DM'), ('JUSB2', 'B7', 'USBD_DM'),
    ('JUSB2', '1', 'GND'), ('JUSB2', '2', 'GND'),
    ('JUSB2', '3', 'GND'), ('JUSB2', '4', 'GND'),
    ('RCC1', '1', 'USB_CC1'), ('RCC1', '2', 'GND'),
    ('RCC2', '1', 'USB_CC2'), ('RCC2', '2', 'GND'),

    # ---------------- M-DBG 调试串口 ----------------
    ('JDBG1', '1', 'DBG_TXD'), ('JDBG1', '2', 'DBG_RXD'), ('JDBG1', '3', 'GND'),

    # ---------------- M-SOM SoM 侧占位连接器（引脚表待定，到时整体替换） ----------------
    ('J2', '1', 'P4MDI_AP'), ('J2', '2', 'P4MDI_AN'),
    ('J2', '3', 'P4MDI_BP'), ('J2', '4', 'P4MDI_BN'),
    ('J2', '5', 'USBH_DP'), ('J2', '6', 'USBH_DM'),
    ('J2', '7', 'RS485_RO'), ('J2', '8', 'RS485_DI'), ('J2', '9', 'RS485_DE'),
    ('J2', '10', 'DBG_TXD'), ('J2', '11', 'DBG_RXD'),
]

# 文本标注（x, y, 内容）—— SoM 侧信号一律用导线短桩 + 文本，不画网络端口
TEXTS = [
    (150, 210, "M-PWR-IN  +24V 输入保护"),
    (150, 700, "M-PWR  24V→5V(3A)→3V3(2A)"),
    (600, 190, "M-RS485  3.3V 非隔离 SP3485"),
    (150, 1160, "M-USB  Host(A) / Debug(C)"),
    (400, 1450, "M-DBG 调试串口"),
    (1080, 300, "LCD_485± → U25 pin3/4"),
    (760, 360, "RO/DI/DE → SoM GPIO"),
    (1060, 620, "120Ω+JP3 终端 / 680Ω×2 失效保护 / SM712"),
    (600, 1240, "USBH_DP/DM → SoM USB Host"),
    (300, 1440, "USBD_DP/DM → SoM USB OTG"),
    (250, 320, "P4MDI A/B 对 → SoM ETH MDI (100M)"),
    (1500, 800, "J2 = SoM 侧占位连接器（4x80pin 引脚表待定，到时整体替换）"),
    (1450, 990, "1 AP / 2 AN / 3 BP / 4 BN / 5 USBH_DP / 6 USBH_DM / 7 RO / 8 DI / 9 DE / 10 DBG_TXD / 11 DBG_RXD / 12 NC"),
    (300, 1600, "USB-C CC1/CC2 5.1k 下拉"),
    (560, 690, "5V/3A  BUCK"),
    (560, 1010, "3V3/2A  BUCK"),
]


def run(code, timeout=45):
    body = json.dumps({"code": code}).encode("utf-8")
    req = urllib.request.Request(URL, data=body, headers={"Content-Type": "application/json"})
    try:
        return json.loads(urllib.request.urlopen(req, timeout=timeout).read().decode("utf-8"))
    except Exception as e:
        return {"EXC": str(e)[:200]}


def stubs_from_netlist(pins_by_des):
    """把 netlist 展开成 (x1,y1,x2,y2,net) 短桩。方向=远离器件本体。"""
    out, missing = [], []
    for des, pnum, net in NETLIST:
        comp = pins_by_des.get(des)
        if not comp:
            missing.append((des, pnum, 'no comp'))
            continue
        pin = next((p for p in comp['pins'] if str(p['num']) == str(pnum)), None)
        if not pin:
            missing.append((des, pnum, 'no pin'))
            continue
        cx, cy = comp['x'], comp['y']
        px, py = pin['x'], pin['y']
        if px < cx:
            seg = (px, py, px - STUB, py)
        elif px > cx:
            seg = (px, py, px + STUB, py)
        elif py < cy:
            seg = (px, py, px, py - STUB)
        else:
            seg = (px, py, px, py + STUB)
        out.append(seg + (net,))
    return out, missing


def main():
    ledger = {x['des']: x for x in json.load(open(os.path.join(HERE, "linux_pins.json"), encoding="utf-8"))}
    segs, missing = stubs_from_netlist(ledger)
    print("stubs:", len(segs), " missing:", missing)
    if missing:
        print("!! netlist 与实物不符，先修正"); return 1

    # 几何自校验：不同网络的桩不得共线重叠
    by_path = {}
    bad_overlap = []
    for (x1, y1, x2, y2, net) in segs:
        key = (min(x1, x2), min(y1, y2), max(x1, x2), max(y1, y2))
        if key in by_path and by_path[key] != net:
            bad_overlap.append((key, by_path[key], net))
        by_path[key] = net
    if bad_overlap:
        print("!! 跨网重叠:", bad_overlap); return 1
    print("geometry ok, unique paths:", len(by_path))

    # 分批建线
    created, failed = 0, []
    for i in range(0, len(segs), BATCH):
        chunk = segs[i:i + BATCH]
        arr = [[x1, y1, x2, y2, net] for (x1, y1, x2, y2, net) in chunk]
        code = """
const SEGS = %s;
const out = {ok: 0, bad: []};
for (const [x1, y1, x2, y2, net] of SEGS) {
  try {
    const w = await eda.sch_PrimitiveWire.create([[x1, y1, x2, y2]], net);
    if (w) out.ok++; else out.bad.push({net, x1, y1, why: 'null'});
  } catch(e) { out.bad.push({net, x1, y1, why: String(e).slice(0,100)}); }
}
return out;
""" % json.dumps(arr)
        t0 = time.time()
        r = run(code)
        if not r.get("success"):
            print("BATCH FAIL", i, json.dumps(r, ensure_ascii=False)[:300]); return 1
        created += r["result"]["ok"]
        failed += r["result"]["bad"]
        print("batch %d: ok %d  (%.1fs)" % (i, r["result"]["ok"], time.time() - t0))
        time.sleep(0.3)

    print("wires created:", created, "failed:", len(failed))
    for f in failed[:10]:
        print("   ", f)

    # 文本标注
    if TEXTS:
        arr = [[x, y, t] for (x, y, t) in TEXTS]
        code = """
const T = %s;
const out = {ok: 0, bad: []};
for (const [x, y, s] of T) {
  try { const r = await eda.sch_PrimitiveText.create(x, y, s); if (r) out.ok++; else out.bad.push(s); }
  catch(e) { out.bad.push(s + ':' + String(e).slice(0,60)); }
}
return out;
""" % json.dumps(arr)
        r = run(code)
        print("texts:", json.dumps(r.get("result"), ensure_ascii=False)[:300])

    # 保存
    r = run("await eda.sch_Document.save(); return 1;")
    print("save:", r.get("success"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
