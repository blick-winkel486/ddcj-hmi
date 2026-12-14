# -*- coding: utf-8 -*-
"""M-485 模块落图 v4 —— 连线 + 视觉一次成型

=== 八条铁律（全部为实测代价换来的结论，详见 reference/原理图连线.md）===

1. placeDevice 会自动给每个引脚挂一条【无名短桩】，这是 EDA 行为不是 bug。
2. labelWire / drawWire 只在【引脚干净】时才成功；引脚上有无名线就被拒：
   "引脚 X 已接入网络 (无名)，与目标 Y 冲突，继续会串网"
3. 返回值【不可信】。drawWire 常返回 ok:false / named:null，
   但 getNetlist 显示其实成功了。一律以 getNetlist 为验收口径。
4. 任何写操作都可能返回 partial 并立刻触发【写保护】，之后所有写指令被拒。
   解锁 = 只读核对现场(listComponents+listWires) → write.acknowledge
   （instanceId 必须在顶层，放 params 里不生效）
5. delete 同样会 partial，所以必须【循环删到 0】，不能删一批就走。
   删不彻底导致的残留无名线，是后续所有连线被拒的头号原因。
6. buildBlock 自动连线按"物理就近"不看电气 → 会串网
   （实测把 +24V / GND / LCD_485+ 三路短接）。只用它摆器件，连线自己按网表重建。
7. connectPin 默认画 40 单位长桩，在 60 间距布局下会【戳进相邻器件引脚造成短路】。
   禁用。短桩必须自定义长度。
8. 布局横距 60 / 行距 90，两脚元件引脚距原点各 20
   → 相邻器件引脚间距 = 60-20-20 = 20 → 短桩必须 < 10，取 8，两侧各留 4 安全间隙。

=== 坐标系（本文件的头号陷阱）===
  · drawWire / listPins / listComponents：同一套坐标，器件在 y = 615~780（正值）
  · placeRegion / listRects：x,y 是框【左上角】，y 是【上沿】，+Y 向上
  · 曾经把框的 y 传成负值(-790)，结果框落在 y=-960~-790，与器件差 1500+，
    完全没框住 —— 报错里看不出来，只能靠 getComponentsInRect 反查发现。
  · 因此：画完框必须用 getComponentsInRect 数器件，count 必须 == 器件总数。
"""
import json, urllib.request, time, re, sys

INST = "1eac7a09"
PROXY = "http://127.0.0.1:49720"

# ---- 器件 primitiveId（实测 listComponents 导出，勿手抄）----
DEV = {
    "C10": "28b7d8e44f5badf6", "C11": "059002b036062120",
    "CM1": "c4d65430f7152ffd", "D4": "a02b75231b1a95f4",
    "JP1": "d96fce1a2d5f3d7e", "R10": "c6e3bdeb1d837aca",
    "R11": "0318c129a48f947a", "R12": "0b6aefaf60684a48",
    "R13": "86857d3b618b77e9", "R14": "368b4601386afa56",
    "U25": "84da92cccb722a0e", "U6": "b39bf1bcbcc68416",
}

# ---- 引脚坐标（实测 listPins 导出）----
PIN = {
    "C10.1": (80, 740),  "C10.2": (120, 740),
    "C11.1": (140, 740), "C11.2": (180, 740),
    "CM1.1": (185, 760), "CM1.2": (185, 710),
    "CM1.3": (255, 710), "CM1.4": (255, 760),
    "D4.1": (260, 710),  "D4.3": (280, 780), "D4.2": (300, 710),
    "JP1.1": (320, 745), "JP1.2": (320, 735),
    "R10.1": (380, 740), "R10.2": (420, 740),
    "R11.1": (440, 740), "R11.2": (480, 740),
    "R12.1": (80, 650),  "R12.2": (120, 650),
    "R13.1": (140, 650), "R13.2": (180, 650),
    "R14.1": (200, 650), "R14.2": (240, 650),
    "U25.1": (260, 685), "U25.2": (260, 675), "U25.3": (260, 665), "U25.4": (260, 655),
    "U25.5": (260, 645), "U25.6": (260, 635), "U25.7": (260, 625), "U25.8": (260, 615),
    "U6.1": (305, 665),  "U6.2": (305, 655),  "U6.3": (305, 645),  "U6.4": (305, 635),
    "U6.5": (375, 635),  "U6.6": (375, 645),  "U6.7": (375, 655),  "U6.8": (375, 665),
}
ORG = {"C10": (100, 740), "C11": (160, 740), "CM1": (220, 740), "D4": (280, 740),
       "JP1": (340, 740), "R10": (400, 740), "R11": (460, 740),
       "R12": (100, 650), "R13": (160, 650), "R14": (220, 650),
       "U25": (280, 650), "U6": (340, 650)}

# ---- 网表：SP3485 半双工 + 共模电感 + SM712 + 终端/偏置 ----
NETS = [
    ("GND",      ["U6.5", "C10.2", "C11.2", "D4.2", "R13.2", "U25.2"]),
    ("+3V3",     ["U6.8", "C10.1", "C11.1", "R12.2"]),
    ("485_RX",   ["U6.1"]),
    ("485_TX",   ["U6.4"]),
    ("485_DE",   ["U6.2", "U6.3"]),
    ("485A",     ["U6.6", "R10.1"]),
    ("A_NET",    ["R10.2", "R12.1", "R14.1", "D4.1", "CM1.3"]),
    ("485B",     ["U6.7", "R11.1"]),
    ("B_NET",    ["R11.2", "R13.1", "JP1.1", "D4.3", "CM1.4"]),
    ("TERM2",    ["R14.2", "JP1.2"]),
    ("LCD_485+", ["CM1.1", "U25.3"]),
    ("LCD_485-", ["CM1.2", "U25.4"]),
    ("+24V",     ["U25.1"]),
    ("P4MDIAP",  ["U25.5"]),
    ("P4MDIAN",  ["U25.6"]),
    ("P4MDIBP",  ["U25.7"]),
    ("P4MDIBN",  ["U25.8"]),
]

STUB = 8                 # 相邻引脚间距 20 → 桩长必须 < 10
TITLE = "M-485  Modbus RS485"


def post(cmd, params=None, timeout=180):
    body = json.dumps({"cmd": cmd, "params": params or {}, "instanceId": INST}).encode()
    req = urllib.request.Request(PROXY + "/command", data=body,
                                 headers={"Content-Type": "application/json"})
    return json.loads(urllib.request.build_opener(
        urllib.request.ProxyHandler({})).open(req, timeout=timeout).read())


def get(path):
    req = urllib.request.Request(PROXY + path)
    return json.loads(urllib.request.build_opener(
        urllib.request.ProxyHandler({})).open(req, timeout=30).read())


def ensure_free():
    """写保护解锁：【无条件】acknowledge（instanceId 必须在顶层）

    ⚠️ 关键教训（第 6 轮）：不能用 /health 的 extensionConnected 判断是否被保护。
    实测 health 一直报 extensionConnected:true，但 write.acknowledge 返回
    hadProtection:true —— 保护是【代理侧】状态，health 里根本看不到。
    旧写法因 health 为 true 直接 return，导致 39 条 drawWire 一条都没执行。
    """
    try:
        r = post("write.acknowledge", {"instanceId": INST})
        had = r.get("hadProtection")
    except Exception:
        had = None
    time.sleep(0.25)
    return had


def _ids(cmd, key="data"):
    try:
        return [x["primitiveId"] for x in (post(cmd).get(key) or [])]
    except Exception:
        return []


def _wipe(kind, rounds=6):
    """循环删到 0。delete 会 partial，删一批就走 = 残留 = 后续全被拒"""
    prev = None
    for rd in range(rounds):
        ids = _ids(kind)
        if not ids:
            return True
        ensure_free()
        if prev == len(ids):
            time.sleep(1.0)      # 卡住 → 多等等再试
        prev = len(ids)
        for i in range(0, len(ids), 10):
            try:
                post("schematic.delete", {"primitiveIds": ids[i:i + 10]})
            except Exception:
                pass
            time.sleep(0.4)
        print("   %s round%d 剩 %d" % (kind.split('.')[-1], rd, len(_ids(kind))), flush=True)
    return not _ids(kind)


def clear_all():
    """线 → 标签 → 框 → 标题，逐类清干净"""
    r = [_wipe("schematic.listWires"),
         _wipe("schematic.listNetLabels"),
         _wipe("schematic.listRects"),
         _wipe("schematic.listTexts")]
    return all(r)


# 符号比两脚元件宽的器件：横向外扩 35（而非 20），8 单位短桩会戳进邻居
# → 这些器件的短桩改走【垂直】方向
WIDE = {
    "CM1.1": (0, +1), "CM1.2": (0, -1),     # 左列：下引脚朝下 / 上引脚朝上
    "CM1.3": (0, -1), "CM1.4": (0, +1),     # 右列同理
}


def stub_end(pin):
    """从引脚尖端【相对器件原点向外】延伸，绝对不探入本体，也不会戳到邻居"""
    ref = pin.split(".")[0]
    px, py = PIN[pin]; ox, oy = ORG[ref]
    if pin in WIDE:
        dx, dy = WIDE[pin]
        return (px + dx * STUB, py + dy * STUB)
    if px < ox:  return (px - STUB, py)
    if px > ox:  return (px + STUB, py)
    if py < oy:  return (px, py - STUB)
    return (px, py + STUB)


def netlist():
    """⚠️ 网络名带【尾随空格】（'$1N160 '）—— 不 strip 会导致验收比较全部误报缺失"""
    s = post("schematic.getNetlist")["data"]["netlist"]
    return [(n.strip(), [p.split()[0] for p in b.replace('\r', '').split('\n') if p.strip()])
            for n, b in re.findall(r'\(\s*\r?\n\s*([^\r\n]+)\r?\n(.*?)\)\s*\r?\n', s, re.S)]


def main():
    ensure_free()
    ok = clear_all()
    print("清空:", ok, "剩导线", len(_ids("schematic.listWires")), flush=True)

    # ---- 连线：迭代补齐 ----
    # 写保护有【分钟级冷却】，一轮 39 条只能成功约 44%。
    # 所以不指望一次到位，而是：每轮算缺失引脚 → ack → 补画，直到全齐或轮数用尽。
    want = {n: sorted(p.replace('.', '-') for p in ps) for n, ps in NETS}
    nl = None
    for rd in range(8):
        missing = []
        nl = netlist()
        got = {n: sorted(ps) for n, ps in nl if not n.startswith("$")}
        for net, pins in NETS:
            for pin in pins:
                if pin not in PIN:
                    continue
                if pin.replace('.', '-') not in got.get(net, []):
                    missing.append((net, pin))
        if not missing:
            print("第%d轮：无缺失，收敛 ✅" % rd, flush=True)
            break
        print("第%d轮：缺 %d 个引脚，补画中…" % (rd, len(missing)), flush=True)
        for net, pin in missing:
            ensure_free()
            x0, y0 = PIN[pin]; x1, y1 = stub_end(pin)
            try:
                post("schematic.drawWire", {"net": net, "points": [[x0, y0], [x1, y1]]})
            except Exception as e:
                print("   EXC", pin, str(e)[:70], flush=True)
            time.sleep(0.7)
        time.sleep(1.0)

    # ---- 铁律 3：不看返回值，用网表验收 ----
    nl = netlist()
    named = [(n, ps) for n, ps in nl if not n.startswith("$")]
    auto = [n for n, _ in nl if n.startswith("$")]
    got = {n: sorted(ps) for n, ps in named}
    print("\n--- 网表验收 ---", flush=True)
    print("具名 %d / 期望 %d ；自动网名残留 %d" % (len(named), len(NETS), len(auto)), flush=True)
    for n in sorted(want):
        g = got.get(n, [])
        flag = "OK " if sorted(want[n]) == g else ("缺失" if n not in got else "不全")
        print("   %-4s %-10s 期望%d 实得%d  %s" % (flag, n, len(want[n]), len(g),
              "" if flag == "OK " else "差:" + str(set(want[n]) - set(g))), flush=True)
    if auto:
        print("   自动网名:", auto, flush=True)

    # ---- 视觉：重画虚线框 + 标题（modifyText 在 4.1.78 不可用 → 删了重放）----
    xs = [p[0] for p in PIN.values()] + [o[0] for o in ORG.values()]
    ys = [p[1] for p in PIN.values()] + [o[1] for o in ORG.values()]
    pad, band = 25, 55                      # 四周留白 / 顶部标题带
    x1, x2 = min(xs) - pad - STUB, max(xs) + pad + STUB
    ylo, yhi = min(ys) - pad - STUB, max(ys) + pad + STUB + band
    ensure_free()
    r = post("schematic.placeRegion", {
        "x": x1, "y": yhi, "width": x2 - x1, "height": yhi - ylo, "title": TITLE})
    print("\nplaceRegion:", json.dumps(r.get("data") or (r.get("error") or {}),
                                       ensure_ascii=False)[:260], flush=True)

    # ---- 铁律补充：画完必须数一遍框内器件 ----
    rects = post("schematic.listRects").get("data") or []
    if rects:
        rid = rects[-1]["primitiveId"]
        c = post("schematic.getComponentsInRect", {"rectId": rid})
        d = c.get("data") or {}
        print("框内器件 %s / 期望 12  %s" % (d.get("count"),
              "✅" if d.get("count") == 12 else "❌ 框没框全"),
              flush=True)
        # 标题是否压在器件上：标题 y 应高于器件最高引脚
        print("框 span:", json.dumps(d.get("span"), ensure_ascii=False), flush=True)

    s = post("schematic.save")
    print("\nsave:", json.dumps(s.get("data"), ensure_ascii=False)[:160], flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
