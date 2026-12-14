# -*- coding: utf-8 -*-
"""M-485 模块落图 v5（终版）—— 连线 + 视觉 + 持久性验证一次跑通

=== 核心机制（v4 实测推翻了两条旧假设，这里是修正后的真相）===

真相 A：drawWire 的"同一网络只命名一次"会造成【死锁】
    第 1 个引脚 → 线画好 + 命名 ✅
    第 2..N 个引脚 → 线画好但【不命名】，变成 net:"" 的哑线 ❌
    于是这些引脚变成"已接入网络(无名)"，之后任何 drawWire/labelWire 全被拒。
    → 实测 39 条里只成了 17 条，剩下 22 条连续 7 轮卡住不动。

真相 B：/health 的 extensionConnected 看不到【写保护】
    保护是代理侧状态，与 EDA 连接状态无关。health 一直 true，
    但 write.acknowledge 返回 hadProtection:true。
    → 必须【无条件】每条写指令前 acknowledge，不能用 health 做判据。

真相 C：写保护有【分钟级冷却】
    一轮 39 条成功率约 44%，不是每次 ack 后都能立刻写。
    → 正确姿势是"迭代补齐"：算缺失 → ack → 补画，而不是指望一次到位。

真相 D：connectPin 默认桩长 40，在 60 间距布局下【戳穿邻居造成短路】
    → 禁用。短桩长度必须自定义。

=== 落图策略（本版）===
① 全清      wires→labels→rects→texts 逐类循环删到 0
② 画线      drawWire 每引脚一根 8 单位短桩（不管返回值）
③ 补名      listWires 找 net:"" 的哑线 → setWireNet 逐个补名（关键！）
④ 验收      getNetlist 比对每个网络的引脚清单
⑤ 画框      placeRegion（本机标题文本会创建失败，属已知问题）
⑥ 补标题    placeText 单独放到框内顶部空白带
⑦ 保存      schematic.save
⑧ 持久性    editor.closeDocument → editor.openDocument → 重新读回比对
"""
import json, urllib.request, time, re, sys

INST = "1eac7a09"
PROXY = "http://127.0.0.1:49720"

# ---- 器件 primitiveId（实测导出，勿手抄）----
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

STUB = 8              # 相邻引脚间距 20 → 桩长必须 < 10
TITLE = "M-485  Modbus RS485"
TXT_X, TXT_Y, TXT_SIZE = 60, 845, 20

# 符号横向外扩 35（比两脚元件宽）→ 短桩改走垂直方向，否则戳穿邻居
WIDE = {"CM1.1": (0, +1), "CM1.2": (0, -1),
        "CM1.3": (0, -1), "CM1.4": (0, +1)}


def post(cmd, params=None, timeout=180):
    body = json.dumps({"cmd": cmd, "params": params or {}, "instanceId": INST}).encode()
    return json.loads(urllib.request.build_opener(urllib.request.ProxyHandler({})).open(
        urllib.request.Request(PROXY + "/command", data=body,
                              headers={"Content-Type": "application/json"}),
        timeout=timeout).read())


def ack():
    """【无条件】解锁。health 看不到保护，别拿它当判据"""
    try:
        return post("write.acknowledge", {"instanceId": INST}).get("hadProtection")
    except Exception:
        return None


def wires():
    try:
        return post("schematic.listWires").get("data") or []
    except Exception:
        return []


def _ids(cmd):
    try:
        return [x["primitiveId"] for x in (post(cmd).get("data") or [])]
    except Exception:
        return []


def _wipe(kind, rounds=6):
    """循环删到 0。删一批就走 = 残留 = 后续全被拒（v4 血泪）"""
    prev = None
    for rd in range(rounds):
        ids = _ids(kind)
        if not ids:
            return True
        ack()
        if prev == len(ids):
            time.sleep(1.0)
        prev = len(ids)
        for i in range(0, len(ids), 10):
            try:
                post("schematic.delete", {"primitiveIds": ids[i:i + 10]})
            except Exception:
                pass
            time.sleep(0.4)
    return not _ids(kind)


def stub_end(pin):
    """相对器件原点【向外】延伸：不探入本体，也不戳到邻居"""
    ref = pin.split(".")[0]
    px, py = PIN[pin]; ox, oy = ORG[ref]
    if pin in WIDE:
        dx, dy = WIDE[pin]
        return (px + dx * STUB, py + dy * STUB)
    if px < ox:  return (px - STUB, py)
    if px > ox:  return (px + STUB, py)
    if py < oy:  return (px, py - STUB)
    return (px, py + STUB)


def stub_index():
    """几何 → 目标网名，用于给哑线补名"""
    m = {}
    for net, pins in NETS:
        for pin in pins:
            if pin in PIN:
                m[tuple(sorted((tuple(PIN[pin]), tuple(stub_end(pin)))))] = net
    return m


def netlist():
    """⚠️ 网络名带【尾随空格】——不 strip 会让验收比较全部误报缺失"""
    s = post("schematic.getNetlist")["data"]["netlist"]
    return [(n.strip(), [p.split()[0] for p in b.replace('\r', '').split('\n') if p.strip()])
            for n, b in re.findall(r'\(\s*\r?\n\s*([^\r\n]+)\r?\n(.*?)\)\s*\r?\n', s, re.S)]


def main():
    # ---------- ① 全清 ----------
    print("=== ① 全清 ===", flush=True)
    for k in ["schematic.listWires", "schematic.listNetLabels",
              "schematic.listRects", "schematic.listTexts"]:
        print("   %-26s %s" % (k.split('.')[-1], _wipe(k)), flush=True)

    idx = stub_index()

    # ---------- ② 画线（drawWire，不看返回值） ----------
    print("\n=== ② 画短桩 ===", flush=True)
    for net, pins in NETS:
        for pin in pins:
            if pin not in PIN:
                continue
            ack()
            x0, y0 = PIN[pin]; x1, y1 = stub_end(pin)
            try:
                post("schematic.drawWire", {"net": net, "points": [[x0, y0], [x1, y1]]})
            except Exception:
                pass
            time.sleep(0.55)
    print("   导线数 %d" % len(wires()), flush=True)

    # ---------- ③ 补名（关键：解开 drawWire 的命名死锁） ----------
    print("\n=== ③ setWireNet 补名 ===", flush=True)
    for rd in range(5):
        todo = []
        for w in wires():
            ln = w.get("line") or []
            if len(ln) != 4:
                continue
            key = tuple(sorted(((ln[0], ln[1]), (ln[2], ln[3]))))
            tgt = idx.get(key)
            if tgt and (w.get("net") or "").strip() != tgt:
                todo.append((w["primitiveId"], tgt))
        if not todo:
            print("   第%d轮：全部已命名 ✅" % rd, flush=True)
            break
        print("   第%d轮：%d 条待补名" % (rd, len(todo)), flush=True)
        for wid, tgt in todo:
            ack()
            try:
                post("schematic.setWireNet", {"primitiveId": wid, "net": tgt})
            except Exception:
                pass
            time.sleep(0.6)
        time.sleep(0.8)

    # ---------- ④ 验收 ----------
    print("\n=== ④ 网表验收 ===", flush=True)
    want = {n: sorted(p.replace('.', '-') for p in ps) for n, ps in NETS}
    nl = netlist()
    got = {n: sorted(ps) for n, ps in nl if not n.startswith("$")}
    auto = [n for n, _ in nl if n.startswith("$")]
    bad = 0
    print("   具名 %d / 期望 %d ；自动网名残留 %d" % (len(got), len(NETS), len(auto)), flush=True)
    for n in sorted(want):
        g = got.get(n, [])
        ok = want[n] == g
        bad += 0 if ok else 1
        print("   %-4s %-10s 期望%d 实得%d %s" % (
            "OK " if ok else "不全", n, len(want[n]), len(g),
            "" if ok else "差:" + str(set(want[n]) - set(g))), flush=True)
    if auto:
        print("   自动网名:", auto, flush=True)
    print("   >>> %s" % ("全部通过 ✅" if bad == 0 else "仍有 %d 个网络不全 ❌" % bad), flush=True)

    # ---------- ⑤ 虚线框 ----------
    print("\n=== ⑤ 虚线框 ===", flush=True)
    ack(); time.sleep(0.4)
    xs = [p[0] for p in PIN.values()]; ys = [p[1] for p in PIN.values()]
    pad, band = 25, 55
    x1 = min(xs) - pad - STUB; x2 = max(xs) + pad + STUB
    yhi = max(ys) + pad + STUB + band; ylo = min(ys) - pad - STUB
    r = post("schematic.placeRegion", {"x": x1, "y": yhi, "width": x2 - x1,
                                       "height": yhi - ylo, "title": TITLE})
    print("   ", json.dumps(r.get("data") or (r.get("error") or {}),
                            ensure_ascii=False)[:260], flush=True)
    time.sleep(0.8)

    rects = post("schematic.listRects").get("data") or []
    if rects:
        rid = rects[-1]["primitiveId"]
        c = (post("schematic.getComponentsInRect", {"rectId": rid}).get("data") or {})
        print("   框内器件 %s / 期望 12  %s" % (c.get("count"),
              "✅" if c.get("count") == 12 else "❌"), flush=True)
        print("   span:", json.dumps(c.get("span"), ensure_ascii=False), flush=True)

    # ---------- ⑥ 标题（placeRegion 建不出标题 → 单独 placeText） ----------
    print("\n=== ⑥ 区块标题 ===", flush=True)
    ack(); time.sleep(0.4)
    t = _ids("schematic.listTexts")
    if t:
        post("schematic.delete", {"primitiveIds": t}); time.sleep(0.8)
    r = post("schematic.placeText", {"x": TXT_X, "y": TXT_Y,
                                     "content": TITLE, "fontSize": TXT_SIZE})
    print("   ", json.dumps(r.get("data") or (r.get("error") or {}),
                            ensure_ascii=False)[:240], flush=True)
    time.sleep(0.8)

    before = {"wires": len(wires()), "labels": len(_ids("schematic.listNetLabels")),
              "rects": len(rects), "texts": len(_ids("schematic.listTexts"))}
    print("   保存前:", before, flush=True)

    # ---------- ⑦ 保存 ----------
    ack(); time.sleep(0.4)
    print("\n=== ⑦ 保存 ===", flush=True)
    print("   ", json.dumps(post("schematic.save").get("data"),
                            ensure_ascii=False)[:160], flush=True)

    # ---------- ⑧ 关闭重开，验证持久性 ----------
    print("\n=== ⑧ 关闭重开验证持久性 ===", flush=True)
    time.sleep(1.0)
    try:
        post("editor.closeDocument", {})
    except Exception as e:
        print("   close EXC", str(e)[:160], flush=True)
    time.sleep(2.0)
    try:
        post("editor.openDocument", {"title": "P1.Schematic1"})
    except Exception as e:
        print("   open EXC", str(e)[:200], flush=True)
    time.sleep(2.5)
    ack(); time.sleep(0.5)

    after = {"wires": len(wires()), "labels": len(_ids("schematic.listNetLabels")),
             "rects": len(_ids("schematic.listRects")),
             "texts": len(_ids("schematic.listTexts"))}
    print("   重开后:", after, flush=True)
    print("   一致?", "✅ 是" if before == after else "❌ 否！丢失内容")

    nl2 = netlist()
    got2 = {n: sorted(ps) for n, ps in nl2 if not n.startswith("$")}
    print("   重开后具名网络 %d" % len(got2), flush=True)
    for n in sorted(want):
        g = got2.get(n, [])
        if want[n] != g:
            print("      ⚠️ %-10s 期望%d 实得%d 差:%s" % (n, len(want[n]), len(g),
                  set(want[n]) - set(g)), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
