# -*- coding: utf-8 -*-
"""PCB 布线几何自校验 (推入 EDA 之前先自查)

模型: 任何铜对象 = 一组"核心线段" + 一个半径
  走线   → 1 条线段, 半径 = 线宽/2
  过孔   → 1 个退化点, 半径 = 过孔半径
  焊盘   → 矩形 4 条边, 半径 0
这一套能同时正确处理矩形焊盘(含 78.7x66.9 的大机械定位盘)和圆过孔,
避免了"把大矩形当成小圆"的低估 —— 本项目就因此漏掉过 0.8mil 的真实违规。

查四件事: 跨网铜间距 / 铜到板边 / 工艺下限 / 同层交叉。
输出定位到"最近点", 不是对象起点。
"""
import json
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CLEAR = 6.0
EDGE = 12.0
VIA_PAD, VIA_HOLE = 18.0, 8.0
TRACE_W = 8.0


def _closest_on_seg(px, py, s):
    x1, y1, x2, y2 = s
    dx, dy = x2 - x1, y2 - y1
    L2 = dx * dx + dy * dy
    if L2 == 0:
        return x1, y1
    t = max(0.0, min(1.0, ((px - x1) * dx + (py - y1) * dy) / L2))
    return x1 + t * dx, y1 + t * dy


def seg_pair(a, b):
    def cross(o, p, q):
        return (p[0] - o[0]) * (q[1] - o[1]) - (p[1] - o[1]) * (q[0] - o[0])

    p1, p2 = (a[0], a[1]), (a[2], a[3])
    p3, p4 = (b[0], b[1]), (b[2], b[3])
    d1, d2 = cross(p3, p4, p1), cross(p3, p4, p2)
    d3, d4 = cross(p1, p2, p3), cross(p1, p2, p4)
    if ((d1 > 0) != (d2 > 0)) and ((d3 > 0) != (d4 > 0)):
        x1, y1, x2, y2 = a
        x3, y3, x4, y4 = b
        den = (x1 - x2) * (y3 - y4) - (y1 - y2) * (x3 - x4)
        if abs(den) < 1e-12:
            return 0.0, (x1, y1), (x1, y1)
        t = ((x1 - x3) * (y3 - y4) - (y1 - y3) * (x3 - x4)) / den
        p = (x1 + t * (x2 - x1), y1 + t * (y2 - y1))
        return 0.0, p, p
    cands = []
    for p in (p1, p2):
        q = _closest_on_seg(p[0], p[1], b)
        cands.append((math.hypot(p[0] - q[0], p[1] - q[1]), p, q))
    for q in (p3, p4):
        p = _closest_on_seg(q[0], q[1], a)
        cands.append((math.hypot(p[0] - q[0], p[1] - q[1]), p, q))
    return min(cands, key=lambda c: c[0])


class Obj:
    __slots__ = ("kind", "net", "layer", "cores", "r", "bb")

    def __init__(self, kind, net, layer, cores, r):
        self.kind, self.net, self.layer = kind, net, layer
        self.cores, self.r = cores, r
        xs = [c[0] for c in cores] + [c[2] for c in cores]
        ys = [c[1] for c in cores] + [c[3] for c in cores]
        self.bb = (min(xs) - r, min(ys) - r, max(xs) + r, max(ys) + r)


def rect_cores(cx, cy, hw, hh):
    x0, x1, y0, y1 = cx - hw, cx + hw, cy - hh, cy + hh
    return [(x0, y0, x1, y0), (x1, y0, x1, y1), (x1, y1, x0, y1), (x0, y1, x0, y0)]


def obj_dist(a, b):
    best = (1e18, None, None)
    for ca in a.cores:
        for cb in b.cores:
            d, pa, pb = seg_pair(ca, cb)
            if d < best[0]:
                best = (d, pa, pb)
                if d == 0:
                    return best
    return best


def bb_far(a, b, margin):
    return (a.bb[0] - b.bb[2] > margin or b.bb[0] - a.bb[2] > margin or
            a.bb[1] - b.bb[3] > margin or b.bb[1] - a.bb[3] > margin)


def main(quiet=False):
    plan = json.load(open(os.path.join(HERE, "_pcb_place.json"), encoding="utf-8"))
    routes = json.load(open(os.path.join(HERE, "_pcb_routes.json"), encoding="utf-8"))
    bb = plan["board"]

    objs = []
    for s in routes["segs"]:
        objs.append(Obj("走线", s["net"], s["layer"],
                        [(s["x1"], s["y1"], s["x2"], s["y2"])], s["w"] / 2))
    for v in routes["vias"]:
        objs.append(Obj("过孔", v["net"], -1,
                        [(v["x"], v["y"], v["x"], v["y"])], VIA_PAD / 2))
    for c in plan["columns"]:
        want = plan["pad_row_bot"] if c["row"] == "bot" else plan["pad_row_top"]
        for p in c["pads"]:
            mech = abs(p["y"] - want) > 1
            objs.append(Obj("定位盘" if mech else "焊盘", p["net"] or "__NC__", 1,
                            rect_cores(p["x"], p["y"], p["w"] / 2, p["l"] / 2), 0.0))

    bad = []
    n = len(objs)
    for i in range(n):
        a = objs[i]
        for j in range(i + 1, n):
            b = objs[j]
            if a.net and b.net and a.net == b.net:
                continue
            if a.layer > 0 and b.layer > 0 and a.layer != b.layer:
                continue
            if bb_far(a, b, CLEAR):
                continue
            d, pa, pb = obj_dist(a, b)
            gap = d - a.r - b.r
            if gap < CLEAR - 0.05:
                bad.append((round(gap, 2), a.kind, a.net, round(pa[0], 1), round(pa[1], 1),
                            b.kind, b.net, round(pb[0], 1), round(pb[1], 1)))
    bad.sort()

    edge_bad = []
    for o in objs:
        for x, y in [(c[0], c[1]) for c in o.cores] + [(c[2], c[3]) for c in o.cores]:
            m = min(x - bb["x0"], bb["x1"] - x, y - bb["y0"], bb["y1"] - y) - o.r
            if m < EDGE - 0.05:
                edge_bad.append((round(m, 2), o.kind, o.net, round(x, 1), round(y, 1)))
                break
    edge_bad.sort()

    craft = []
    if VIA_HOLE < 8.0:
        craft.append("过孔孔径 %.1fmil < 8mil(0.2mm)" % VIA_HOLE)
    if (VIA_PAD - VIA_HOLE) / 2 < 4.0:
        craft.append("过孔环宽偏小")
    if TRACE_W < 5.0:
        craft.append("线宽 %.1fmil < 5mil" % TRACE_W)

    if not quiet:
        print("铜对象 %d 个 (走线 %d / 过孔 %d / 焊盘 %d)" % (
            len(objs), len(routes["segs"]), len(routes["vias"]),
            sum(1 for o in objs if o.kind in ("焊盘", "定位盘"))))
        print("不同网络间距违规: %d" % len(bad))
        for b in bad[:14]:
            print("   %.2fmil  %s(%s)@(%.0f,%.0f)  x  %s(%s)@(%.0f,%.0f)" % b)
        print("铜到板边违规: %d" % len(edge_bad))
        for e in edge_bad[:8]:
            print("   %.2fmil  %s(%s)@(%.0f,%.0f)" % e)
        print("工艺检查: %s" % ("OK" if not craft else "; ".join(craft)))
        print("结论: %s" % ("PASS" if not bad and not edge_bad and not craft else "FAIL"))
    return bad, edge_bad, craft


if __name__ == "__main__":
    b, e, c = main()
    sys.exit(0 if not b and not e and not c else 1)
