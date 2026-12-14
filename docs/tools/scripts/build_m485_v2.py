# -*- coding: utf-8 -*-
"""M-485 模块落图（v2）—— 用 drawWire 直接画带网络名的短桩

核心教训（务必看 reference/原理图连线.md）：
  - batchWire + type:"label" 只审计不施工，别拿来接线
  - labelWire 会画桩但标签图元贴不上（attached:false）
  - 只有 drawWire {net, points} 能可靠建立命名网络（实测 154ms，named:true）

策略：每个引脚从尖端向外画一条 8 单位短桩，同名网络靠网络标签自动连通，
     不需要跨器件走长线，因此不会串网。
"""
import json, urllib.request, time, re, sys

INST = "1eac7a09"
PROXY = "http://127.0.0.1:49720"


def post(cmd, params=None, timeout=120):
    body = json.dumps({"cmd": cmd, "params": params or {}, "instanceId": INST}).encode()
    req = urllib.request.Request(PROXY + "/command", data=body,
                                 headers={"Content-Type": "application/json"})
    return json.loads(urllib.request.build_opener(
        urllib.request.ProxyHandler({})).open(req, timeout=timeout).read())


def unlock():
    """写保护解除：先只读核对现场，再 acknowledge"""
    try:
        post("schematic.listComponents")
        post("schematic.listWires")
    except Exception:
        pass
    try:
        a = post("write.acknowledge", {"instanceId": INST})
        d = a.get("data") or {}
        return d.get("acknowledged") or d.get("hadProtection") or False
    except Exception as e:
        print("    unlock ERR %s" % str(e)[:100], flush=True)
        return False


def healthy():
    """注意：health 不是 /command 下的指令，必须走代理端 GET /health。
    用 post("health") 会报"未知指令: health"，别被这个假象误导。"""
    try:
        req = urllib.request.Request(PROXY + "/health")
        d = json.loads(urllib.request.build_opener(
            urllib.request.ProxyHandler({})).open(req, timeout=30).read())
        return bool(d.get("ok")) and bool(d.get("extensionConnected"))
    except Exception:
        return False


# ---------------- 引脚坐标（实测导出，见 pins_dump.json） ----------------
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

# 器件原点（用于判断引脚朝向）
ORG = {"C10": (100, 740), "C11": (160, 740), "CM1": (220, 740), "D4": (280, 740),
       "JP1": (340, 740), "R10": (400, 740), "R11": (460, 740),
       "R12": (100, 650), "R13": (160, 650), "R14": (220, 650),
       "U25": (280, 650), "U6": (340, 650)}

# ---------------- 17 个网络的连接表 ----------------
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

STUB = 8  # 短桩长度，必须 < 相邻引脚间距的一半(=10)


def stub_end(pin):
    """由引脚相对器件原点的位置，决定向外延伸的方向"""
    ref, num = pin.split(".")
    px, py = PIN[pin]
    ox, oy = ORG[ref]
    if px < ox:
        return (px - STUB, py)
    if px > ox:
        return (px + STUB, py)
    if py < oy:
        return (px, py - STUB)
    return (px, py + STUB)


def wire_ids():
    return [x["primitiveId"] for x in (post("schematic.listWires").get("data") or [])]


def main():
    # ---- 0. 确认在线 ----
    if not healthy():
        print("代理不健康，尝试解锁…", flush=True)
        unlock()
        time.sleep(1.0)
        if not healthy():
            print("仍不健康，退出", flush=True)
            return 1

    # ---- 1. 清空现有导线 ----
    ids = wire_ids()
    print("现有导线 %d 条，开始清理" % len(ids), flush=True)
    for i in range(0, len(ids), 10):
        b = ids[i:i + 10]
        r = post("schematic.delete", {"primitiveIds": b})
        if not r.get("ok"):
            print("  批%d 被拒，解锁重试" % (i // 10 + 1), flush=True)
            unlock()
            time.sleep(0.6)
            post("schematic.delete", {"primitiveIds": b})
        time.sleep(0.4)
    print("清理后导线: %d" % len(wire_ids()), flush=True)

    # ---- 2. 逐引脚画带网名短桩 ----
    ok, fail = 0, []
    for net, pins in NETS:
        for pin in pins:
            if pin not in PIN:
                fail.append((net, pin, "引脚坐标缺失"))
                continue
            p0 = list(PIN[pin])
            p1 = list(stub_end(pin))
            r = post("schematic.drawWire", {"net": net, "points": [p0, p1]})
            if not r.get("ok"):
                unlock()
                time.sleep(0.8)
                r = post("schematic.drawWire", {"net": net, "points": [p0, p1]})
            d = r.get("data") or {}
            # 重要：partial 时 ok=False 且 named 缺失，但底层往往已成功。
            # 真正的验收在下面的 getNetlist，这里只做统计。
            if r.get("ok"):
                ok += 1
            else:
                msg = (r.get("error") or {}).get("message") or json.dumps(d, ensure_ascii=False)
                fail.append((net, pin, msg[:120]))
            time.sleep(0.8)
    print("命名成功 %d / 失败 %d" % (ok, len(fail)), flush=True)
    for f in fail:
        print("   FAIL", f, flush=True)

    # ---- 3. 保存 ----
    s = post("schematic.save")
    print("save:", json.dumps(s.get("data"), ensure_ascii=False)[:150], flush=True)

    # ---- 4. 读回核对 ----
    s = post("schematic.getNetlist")["data"]["netlist"]
    nets = re.findall(r'\(\s*\r?\n\s*([^\r\n]+)\r?\n(.*?)\)\s*\r?\n', s, re.S)
    auto = [n for n, _ in nets if n.startswith("$")]
    print("网表网络 %d 个，其中自动网名(未命名) %d 个" % (len(nets), len(auto)), flush=True)
    for n, b in nets:
        ps = [p.split()[0] for p in b.replace('\r', '').split('\n') if p.strip()]
        print("   %-10s %s" % (n, ps), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
