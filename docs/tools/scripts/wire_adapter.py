# -*- coding: utf-8 -*-
"""
转接板接线（路线 B）—— 9 个 0.5mm 下接 FPC 座，按引脚转接。
  · 开发板侧(左) ↔ 模组侧(右)：
      FPC2=FPC5 (方案1 屏 40→40), FPC7=FPC8 (方案2 屏 40→40),
      FPC6=FPC1 (摄像头 CSI40→CAM24), FPC3=FPC4 (触摸 6→6),
      FPC9=背光 6→屏 LEDA/LEDK/PWM (方案2 专用)
  · 出桩规则：单列连接器一律水平出，pin.x<cx → 向左(远离本体)，STUB=12
  · 同名网自动归并；跨网几何不重叠（前置自校验）
"""
import json, os, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
URL  = "http://127.0.0.1:49620/execute"
STUB = 12
BATCH = 20

# 设计位号 → 角色/实物
ROLE = {
    "FPC2": "J_IN_DSI_P1",  "FPC5": "J_OUT_LCD_P1",
    "FPC7": "J_IN_DSI_P2",  "FPC8": "J_OUT_LCD_P2",
    "FPC6": "J_IN_CSI",     "FPC1": "J_OUT_CAM",
    "FPC3": "J_IN_TP",      "FPC4": "J_OUT_TP",
    "FPC9": "J_BL6",
}

def run(code, timeout=90):
    body = json.dumps({"code": code}).encode("utf-8")
    import urllib.request
    req = urllib.request.Request(URL, data=body, headers={"Content-Type": "application/json"})
    try:
        return json.loads(urllib.request.urlopen(req, timeout=timeout).read().decode("utf-8"))
    except Exception as e:
        return {"EXC": str(e)[:200]}

def load_pins():
    raw = json.loads(open(os.path.join(HERE, "_pins_full.json"), encoding="utf-8").read())
    d = json.loads(raw["result"])
    out = {}
    for des, v in d.items():
        pins = {p["n"]: (p["x"], p["y"]) for p in v["pins"] if p["x"] == min(p["x"] for p in v["pins"])}
        out[des] = {"cx": v["cx"], "cy": v["cy"], "pins": pins}
    return out

def expand(p):
    return p if isinstance(p, list) else [p]

def build_nets():
    m = json.load(open(os.path.join(HERE, "adapter_board_map.json"), encoding="utf-8"))
    nets = {}          # net -> list of (des, pin)
    def add(net, des, pins):
        nets.setdefault(net, []).extend((des, p) for p in expand(pins))

    # ---- 屏 方案1 (FPC2→FPC5) ----
    for w in m["wires"]:
        if w["from"][0] == "J_IN_DSI" and w["to"][0] == "J_OUT_LCD":
            add(w["net"], "FPC2", w["from"][1]); add(w["net"], "FPC5", w["to"][1])
    # ---- 屏 方案2 (FPC7→FPC8) —— 去掉背光三项 ----
    for w in m["wires"]:
        if w["from"][0] == "J_IN_DSI" and w["to"][0] == "J_OUT_LCD":
            if w["net"] in ("LCD_LEDA", "LCD_LEDK", "LCD_PWM"):
                continue
            add(w["net"], "FPC7", w["from"][1]); add(w["net"], "FPC8", w["to"][1])
    # ---- 背光 方案2：FPC9(开发板6pin背光) → 屏背光脚 (FPC8) ----
    add("BL_12V", "FPC9", [1, 2]); add("BL_12V", "FPC8", [39, 40])   # 12V → LEDA
    add("GND",    "FPC9", [5, 6]); add("GND",    "FPC8", [31, 32])   # GND → LEDK
    add("BL_PWM", "FPC9", 4);       add("BL_PWM", "FPC8", 27)          # PWM → 屏PWM
    # ---- 摄像头 (FPC6→FPC1) ----
    for w in m["wires"]:
        if w["from"][0] == "J_IN_CSI" and w["to"][0] == "J_OUT_CAM":
            add(w["net"], "FPC6", w["from"][1]); add(w["net"], "FPC1", w["to"][1])
    # ---- 触摸 (FPC3→FPC4) ----
    for w in m["wires"]:
        if w["from"][0] == "J_IN_TP" and w["to"][0] == "J_OUT_TP":
            add(w["net"], "FPC3", w["from"][1]); add(w["net"], "FPC4", w["to"][1])
    return nets

def main():
    P = load_pins()
    nets = build_nets()

    # ---- 生成桩段 ----
    segs, missing = [], []
    for net, pins in nets.items():
        for des, pn in pins:
            c = P.get(des)
            if not c or pn not in c["pins"]:
                missing.append((net, des, pn)); continue
            px, py = c["pins"][pn]
            if px < c["cx"]:
                seg = (px, py, px - STUB, py)
            else:
                seg = (px, py, px + STUB, py)
            segs.append(seg + (net,))
    print("nets:", len(nets), "stubs:", len(segs))
    if missing:
        print("!! MISSING:", missing[:20]); return 1

    # ---- 几何自校验：不同网不得共用同一条桩路径 ----
    by_path, bad = {}, []
    for (x1, y1, x2, y2, net) in segs:
        key = (min(x1, x2), min(y1, y2), max(x1, x2), max(y1, y2))
        if key in by_path and by_path[key] != net:
            bad.append((key, by_path[key], net))
        by_path[key] = net
    if bad:
        print("!! 跨网重叠:", bad); return 1
    print("geometry ok, unique paths:", len(by_path))

    # ---- 清空已有导线 ----
    r = run("""
    const w = await eda.sch_PrimitiveWire.getAll();
    if (w.length) await eda.sch_PrimitiveWire.delete(w.map(x => x.getState_PrimitiveId()));
    await eda.sch_Document.save();
    return w.length;""", timeout=120)
    print("cleared:", r.get("result"))

    # ---- 建线（分批 + 重试） ----
    ok_total, failed = 0, []
    for i in range(0, len(segs), BATCH):
        chunk = segs[i:i + BATCH]
        code = """
const S = %s;
let ok = 0; const bad = [];
for (const [x1, y1, x2, y2, net] of S) {
  let done = false;
  for (let a = 0; a < 4 && !done; a++) {
    try { const w = await eda.sch_PrimitiveWire.create([[x1, y1, x2, y2]], net); if (w) { ok++; done = true; } } catch (e) {}
    if (!done) await new Promise(r => setTimeout(r, 120));
  }
  if (!done) bad.push(net);
}
return {ok, bad};
""" % json.dumps([[a, b, c, d, n] for (a, b, c, d, n) in chunk])
        res = run(code, timeout=90)
        rr = res.get("result") or {}
        ok_total += rr.get("ok", 0)
        failed += rr.get("bad", [])
        print("  batch %3d: ok %d" % (i, rr.get("ok", 0)))
        time.sleep(0.35)
    print("wires ok:", ok_total, "/", len(segs), "failed:", failed[:10])
    run("await eda.sch_Document.save(); return 1;")

    # ---- 回读核对：每个网段数 + 有无空网名哑线 ----
    r = run("""
    const w = await eda.sch_PrimitiveWire.getAll();
    const cnt = {}; let empty = 0;
    for (const x of w) { const n = x.net || '(empty)'; cnt[n] = (cnt[n]||0)+1; if (!x.net) empty++; }
    return {total: w.length, cnt, empty};""", timeout=90)
    rr = r.get("result") or {}
    print("readback total:", rr.get("total"), "empty-net segs:", rr.get("empty"))
    for k in sorted(rr.get("cnt", {}).keys()):
        print("   %-12s %d" % (k, rr["cnt"][k]))

    # ---- DRC ----
    for k in range(3):
        r = run("return await eda.sch_Drc.check(true,false,true);", timeout=120)
        print("drc[%d]:" % k, json.dumps(r.get("result"), ensure_ascii=False)[:500])
        time.sleep(1.2)
    return 0

if __name__ == "__main__":
    sys.exit(main())
