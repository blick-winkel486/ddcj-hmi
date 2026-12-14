# -*- coding: utf-8 -*-
"""把规划好的 PCB 几何推送进 EDA (Route B 桥接)

顺序: 清旧铜 -> 画板框 -> 摆放/旋转器件 -> 批量灌走线与过孔 -> 自检回读
桥接 /execute 有 30s 硬超时, 所以按批发送, 每批都是独立可重试的。
"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bridge_exec import run

HERE = os.path.dirname(os.path.abspath(__file__))
PCB_DOC = "cf72e013a8ea75eb"     # PCB1 文档 uuid
OUTLINE_LAYER = 11
TRACE_W = 8.0
BATCH = 30                       # 每批创建的对象数


def fnum(v):
    s = "%.2f" % v
    if s.endswith(".00"):
        s = s[:-3]
    elif s.endswith("0"):
        s = s[:-1]
    return s


def js_str(s):
    return '"' + str(s).replace('\\', '\\\\').replace('"', '\\"') + '"'


def open_pcb():
    r = run('await eda.dmt_EditorControl.openDocument(%s); return {ok:true};' % js_str(PCB_DOC))
    return r


def layout():
    plan = json.load(open(os.path.join(HERE, "_pcb_place.json"), encoding="utf-8"))
    routes = json.load(open(os.path.join(HERE, "_pcb_routes.json"), encoding="utf-8"))
    return plan, routes


def wipe():
    """清空既有走线 / 过孔 / 覆铜, 保证可重复构建"""
    code = """
var n1 = (await eda.pcb_PrimitiveLine.getAllPrimitiveId()).length;
await eda.pcb_PrimitiveLine.delete(await eda.pcb_PrimitiveLine.getAllPrimitiveId());
var n2 = (await eda.pcb_PrimitiveVia.getAllPrimitiveId()).length;
await eda.pcb_PrimitiveVia.delete(await eda.pcb_PrimitiveVia.getAllPrimitiveId());
var n3 = (await eda.pcb_PrimitivePour.getAllPrimitiveId()).length;
await eda.pcb_PrimitivePour.delete(await eda.pcb_PrimitivePour.getAllPrimitiveId());
return {lines:n1, vias:n2, pours:n3};
"""
    return run(code)


def draw_outline(bb):
    """★ 板框必须用 Polyline，不能用 PrimitiveLine（2026-10-27 修正）。

    官方文档 PCB_PrimitiveLine.md：「板框层（BOARD_OUTLINE=11）须用 Polyline 绘制，
    本接口不适用」。用 Line 建的线 API 读得到、几何也闭合，但 EDA 不认作板框，
    导出 Gerber / 下单会告警「该PCB没有板框层线条」。
    源码里板框是 POLY 记录，导出对象类型是 'BoardOutline'，与 LINE 是两回事。
    """
    x0, y0, x1, y1 = bb["x0"], bb["y0"], bb["x1"], bb["y1"]
    path = [fnum(x0), fnum(y0), "L",
            fnum(x1), fnum(y0),
            fnum(x1), fnum(y1),
            fnum(x0), fnum(y1),
            fnum(x0), fnum(y0)]          # 末点回到起点 = 闭合
    code = ('var poly = eda.pcb_MathPolygon.createPolygon(%s);\n'
            'var made = await eda.pcb_PrimitivePolyline.create("", %d, poly, 5, false);\n'
            'return {ok: (made ? 1 : 0)};'
            % (json.dumps(path), OUTLINE_LAYER))
    return run(code)


def place_components(plan):
    cols = plan["columns"]
    code = """
var comps = await eda.pcb_PrimitiveComponent.getAllPrimitiveId();
var map = {};
for (var i=0;i<comps.length;i++){
  var c = await eda.pcb_PrimitiveComponent.get(comps[i]);
  map[c.designator] = comps[i];
}
var out = [];
var want = %s;
for (var k=0;k<want.length;k++){
  var w = want[k], id = map[w.des];
  if (!id) { out.push([w.des, 'NOT_FOUND']); continue; }
  await eda.pcb_PrimitiveComponent.modify(id, {rotation: w.rot});
  await eda.pcb_PrimitiveComponent.modify(id, {x: w.x, y: w.y});
  var g = await eda.pcb_PrimitiveComponent.get(id);
  out.push([w.des, g.x, g.y, g.rotation]);
}
return out;
""" % json.dumps([{"des": c["des"], "x": c["origin"][0], "y": c["origin"][1], "rot": c["rot"]}
                   for c in cols])
    return run(code)


def verify_placement(plan):
    code = """
var comps = await eda.pcb_PrimitiveComponent.getAllPrimitiveId();
var out = [];
for (var i=0;i<comps.length;i++){
  var c = await eda.pcb_PrimitiveComponent.get(comps[i]);
  var pins = await eda.pcb_PrimitiveComponent.getAllPinsByPrimitiveId(comps[i]);
  var arr = [];
  for (var j=0;j<pins.length;j++) arr.push([Math.round(pins[j].x*10)/10, Math.round(pins[j].y*10)/10, pins[j].net]);
  out.push({des:c.designator, x:Math.round(c.x*10)/10, y:Math.round(c.y*10)/10, rot:c.rotation, pads:arr});
}
return out;
"""
    res = run(code)
    if "result" not in res:
        return None, res
    got = {c["des"]: c for c in res["result"]}
    bad = []
    for c in plan["columns"]:
        g = got.get(c["des"])
        if not g:
            bad.append((c["des"], "missing"))
            continue
        if abs(g["x"] - c["origin"][0]) > 0.5 or abs(g["y"] - c["origin"][1]) > 0.5:
            bad.append((c["des"], "origin", g["x"], g["y"], c["origin"]))
            continue
        # 比对焊盘集合(位置 + 网络), 顺序无关, 因为旋转后编号会被 EDA 重排
        want = sorted([(round(p["x"], 1), round(p["y"], 1), p["net"]) for p in c["pads"]])
        have = sorted([(round(p[0], 1), round(p[1], 1), p[2]) for p in g["pads"]])
        if want != have:
            miss = [w for w in want if w not in have][:3]
            extra = [h for h in have if h not in want][:3]
            bad.append((c["des"], "pads", miss, extra))
    return bad, res


def push_routes(routes):
    ops = []
    for s in routes["segs"]:
        ops.append('L(%s,%d,%s,%s,%s,%s,%s)' % (
            js_str(s["net"]), s["layer"], fnum(s["x1"]), fnum(s["y1"]),
            fnum(s["x2"]), fnum(s["y2"]), fnum(s["w"])))
    for v in routes["vias"]:
        ops.append('V(%s,%s,%s)' % (js_str(v["net"]), fnum(v["x"]), fnum(v["y"])))

    pre = """
async function L(net, layer, x1, y1, x2, y2, w){
  await eda.pcb_PrimitiveLine.create(net, layer, x1, y1, x2, y2, w, false);
}
async function V(net, x, y){
  await eda.pcb_PrimitiveVia.create(net, x, y, 8, 18, 0, "", null, false);
}
"""
    total = len(ops)
    done, fails = 0, []
    t0 = time.time()
    for i in range(0, total, BATCH):
        chunk = ops[i:i + BATCH]
        code = pre + "\n".join(chunk) + "\nreturn {ok:1};"
        t = time.time()
        r = run(code, timeout=60)
        if "result" not in r:
            # 逐条重试, 定位到底哪一条失败
            for op in chunk:
                rr = run(pre + op + "\nreturn {ok:1};", timeout=40)
                if "result" not in rr:
                    fails.append((op[:120], str(rr)[:160]))
                else:
                    done += 1
        else:
            done += len(chunk)
        print("  批 %3d-%3d  %5.1fs  ok=%d/%d" % (i + 1, min(i + BATCH, total),
                                                 time.time() - t, done, total))
    print("推送完成: 成功 %d / %d, 失败 %d, 总耗时 %.1fs" % (done, total, len(fails), time.time() - t0))
    for f in fails[:10]:
        print("   FAIL", f)


def nudge(per=40):
    """建完后把所有走线/过孔"同值刷新"一遍。

    实测(2026-10-26): 用 pcb_PrimitiveLine.create / PrimitiveVia.create 建的图元,
    EDA 的连通性判定不认 —— 整板 144 条 Connection Error, 而几何上完全重合。
    对每个对象做一次**参数不变的 modify** 后, 该网络立刻判为连通(实测 3 条错误归零)。
    所以推送流程必须多这一道 nudge, 否则 DRC 永远过不了。
    """
    total = 0
    fails = []
    code_head = "async function N(){const o=[];"
    # 走线
    ids = run("return await eda.pcb_PrimitiveLine.getAllPrimitiveId();")
    lids = (ids.get("result") or []) if isinstance(ids, dict) else []
    for i in range(0, len(lids), per):
        chunk = lids[i:i + per]
        code = ("var ids=%s;var n=0;"
                "for(var i=0;i<ids.length;i++){"
                "var L=await eda.pcb_PrimitiveLine.get(ids[i]);"
                "if(L.layer===11) continue;"
                "await eda.pcb_PrimitiveLine.modify(ids[i],"
                "{startX:L.startX,startY:L.startY,endX:L.endX,endY:L.endY});n++;}"
                "return n;") % json.dumps(chunk)
        r = run(code, timeout=55)
        if "result" in r:
            total += r["result"]
        else:
            fails.append(("line", i, str(r)[:120]))
        print("  线 nudge %3d-%3d ok" % (i + 1, min(i + per, len(lids))), flush=True)
    # 过孔
    ids = run("return await eda.pcb_PrimitiveVia.getAllPrimitiveId();")
    vids = (ids.get("result") or []) if isinstance(ids, dict) else []
    for i in range(0, len(vids), per):
        chunk = vids[i:i + per]
        code = ("var ids=%s;var n=0;"
                "for(var i=0;i<ids.length;i++){"
                "var V=await eda.pcb_PrimitiveVia.get(ids[i]);"
                "await eda.pcb_PrimitiveVia.modify(ids[i],{x:V.x,y:V.y});n++;}"
                "return n;") % json.dumps(chunk)
        r = run(code, timeout=55)
        if "result" in r:
            total += r["result"]
        else:
            fails.append(("via", i, str(r)[:120]))
        print("  孔 nudge %3d-%3d ok" % (i + 1, min(i + per, len(vids))), flush=True)
    print("nudge 完成: %d 个对象, 失败 %d" % (total, len(fails)))
    for f in fails[:6]:
        print("   FAIL", f)
    return total


def count_objects():
    code = """
return {line:(await eda.pcb_PrimitiveLine.getAllPrimitiveId()).length,
        via:(await eda.pcb_PrimitiveVia.getAllPrimitiveId()).length,
        pour:(await eda.pcb_PrimitivePour.getAllPrimitiveId()).length};
"""
    return run(code)


def readback_actual(plan):
    """回读 EDA 里器件落位后的真实焊盘坐标, 反解出封装内的局部偏移。
    之后布线一律按"真实坐标"算 —— 否则用规划时的近似值会带来 0.5mil 级偏差,
    在 6mil 线距上就是 8% 的余量损失。"""
    code = """
var comps = await eda.pcb_PrimitiveComponent.getAllPrimitiveId();
var out = [];
for (var i=0;i<comps.length;i++){
  var c = await eda.pcb_PrimitiveComponent.get(comps[i]);
  var pins = await eda.pcb_PrimitiveComponent.getAllPinsByPrimitiveId(comps[i]);
  var arr = [];
  for (var j=0;j<pins.length;j++) arr.push([pins[j].x, pins[j].y, pins[j].net, pins[j].pad]);
  out.push({des:c.designator, x:c.x, y:c.y, rot:c.rotation, pads:arr});
}
return out;
"""
    res = run(code)
    if "result" not in res:
        return None
    return res["result"]


def save_actual(plan):
    got = readback_actual(plan)
    if not got:
        return None
    out = {}
    for c in got:
        X, Y, rot = c["x"], c["y"], c["rot"]
        loc = []
        for (px, py, net, pad) in c["pads"]:
            if rot == 180:
                dx, dy = X - px, Y - py
            else:
                dx, dy = px - X, py - Y
            loc.append({"dx": round(dx, 4), "dy": round(dy, 4), "net": net,
                        "w": pad[1], "l": pad[2]})
        out[c["des"]] = {"origin": [round(X, 3), round(Y, 3)], "rot": rot, "pads": loc}
    p = os.path.join(HERE, "_pcb_pads_actual.json")
    with open(p, "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False, indent=1)
    return p


def main():
    step = sys.argv[1] if len(sys.argv) > 1 else "all"
    plan, routes = layout()
    open_pcb()

    if step in ("all", "wipe"):
        print("清空旧铜:", wipe())
    if step in ("all", "outline"):
        print("画板框:", draw_outline(plan["board"]))
    if step in ("all", "place"):
        print("摆放器件:", place_components(plan))
    if step in ("all", "readback"):
        p = save_actual(plan)
        print("实测焊盘坐标 ->", p)
    if step in ("all", "route"):
        push_routes(routes)
    if step in ("all", "nudge"):
        nudge()
    print("对象计数:", count_objects())


if __name__ == "__main__":
    main()
