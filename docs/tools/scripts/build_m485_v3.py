# -*- coding: utf-8 -*-
"""M-485 模块落图（v3 · 终版）

=== 用血泪换来的六条铁律（详见 reference/原理图连线.md）===

1. placeDevice 会自动给每个引脚挂一条【无名短桩】，这是 EDA 行为不是 bug。
2. labelWire / drawWire 只在【引脚干净】时才成功；引脚上有无名线就被拒：
   "引脚 X 已接入网络 (无名)，与目标 Y 冲突，继续会串网"
3. 返回值【不可信】。drawWire 常返回 ok:false / named:null，
   但 getNetlist 显示其实成功了。一律以 getNetlist 为验收口径。
4. 任何写操作都可能返回 partial，并立刻触发【写保护】，
   之后所有写指令被拒。必须 acknowledge 解锁。
5. delete 同样会 partial，所以要【循环删到 0】，不能删一批就走。
6. buildBlock 自动连线按"物理就近"，不看电气，会造成串网
   （实测把 +24V / GND / LCD_485+ 三路短接）。别让它连线。

=== 落图策略 ===
每个引脚从尖端向外画一条 8 单位短桩（< 引脚间距的一半 10），
同名网络靠网络标签自动合并。不需要跨器件走长线，因此不会串网。
"""
import json, urllib.request, time, re, sys

INST = "1eac7a09"
PROXY = "http://127.0.0.1:49720"

# ---------------- 引脚坐标（实测导出） ----------------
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
    "U25.1": (260, 685), "U25.2": (260, 675),
    "U25.3": (260, 665), "U25.4": (260, 655),
    "U25.5": (260, 645), "U25.6": (260, 635),
    "U25.7": (260, 625), "U25.8": (260, 615),
    "U6.1": (305, 665),  "U6.2": (305, 655),
    "U6.3": (305, 645),  "U6.4": (305, 635),
    "U6.5": (375, 635),   "U6.6": (375, 645),
    "U6.7": (375, 655),   "U6.8": (375, 665),
}
ORG = {"C10": (100, 740), "C11": (160, 740), "CM1": (220, 740), "D4": (280, 740),
       "JP1": (340, 740), "R10": (400, 740), "R11": (460, 740),
       "R12": (100, 650), "R13": (160, 650), "R14": (220, 650),
       "U25": (280, 650), "U6": (340, 650)}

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

STUB = 8


def post(cmd, params=None, timeout=120):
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
    """写保护时解除：只读核对现场 → acknowledge（instanceId 必须在顶层）"""
    h = get("/health")
    if h.get("ok") and h.get("extensionConnected"):
        return True
    try:
        post("schematic.listComponents")
        post("schematic.listWires")
    except Exception:
        pass
    try:
        post("write.acknowledge", {"instanceId": INST})
    except Exception:
        pass
    time.sleep(0.8)
    h = get("/health")
    return bool(h.get("ok") and h.get("extensionConnected"))


def wire_ids():
    return [x["primitiveId"] for x in (post("schematic.listWires").get("data") or [])]


def clear_all(rounds=6):
    """delete 也会 partial，必须循环删到 0"""
    prev = None
    for _ in range(rounds):
        ids = wire_ids()
        if not ids:
            return True
        if prev == len(ids):      # 卡住不再减少 → 解锁后再试
            ensure_free()
        prev = len(ids)
        for i in range(0, len(ids), 10):
            try:
                post("schematic.delete", {"primitiveIds": ids[i:i + 10]})
            except Exception:
                pass
            time.sleep(0.35)
        ensure_free()
    return len(wire_ids()) == 0


def stub_end(pin):
    ref = pin.split(".")[0]
    px, py = PIN[pin]
    ox, oy = ORG[ref]
    if px < ox:  return (px - STUB, py)
    if px > ox:  return (px + STUB, py)
    if py < oy:  return (px, py - STUB)
    return (px, py + STUB)


def netlist():
    s = post("schematic.getNetlist")["data"]["netlist"]
    return [(n, [p.split()[0] for p in b.replace('\r', '').split('\n') if p.strip()])
            for n, b in re.findall(r'\(\s*\r?\n\s*([^\r\n]+)\r?\n(.*?)\)\s*\r?\n', s, re.S)]


def main():
    ensure_free()
    print("清空:", clear_all(), "剩导线", len(wire_ids()), flush=True)

    done, fail = 0, []
    for net, pins in NETS:
        for pin in pins:
            if pin not in PIN:
                fail.append((net, pin, "坐标缺失")); continue
            ensure_free()
            p0 = list(PIN[pin]); p1 = list(stub_end(pin))
            try:
                r = post("schematic.labelWire", {"pin": pin, "net": net})
            except Exception as e:
                fail.append((net, pin, "EXC " + str(e)[:60])); continue
            if r.get("ok"):
                done += 1
            else:
                fail.append((net, pin, ((r.get("error") or {}).get("message") or "")[:90]))
            time.sleep(1.0)
    print("labelWire ok=%d fail=%d" % (done, len(fail)), flush=True)
    for f in fail: print("   FAIL", f, flush=True)

    s = post("schematic.save")
    print("save:", json.dumps(s.get("data"), ensure_ascii=False)[:120], flush=True)

    print("--- 最终网表 ---", flush=True)
    nl = netlist()
    named = [(n, ps) for n, ps in nl if not n.startswith("$")]
    auto = [n for n, _ in nl if n.startswith("$")]
    print("具名 %d / 自动网名 %d" % (len(named), len(auto)), flush=True)
    for n, ps in named: print("   %-10s %s" % (n, ps), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
