# -*- coding: utf-8 -*-
"""转接板 PCB 自动布线器 (2 层, 8 方向 A*)

工艺基线（嘉立创 2 层免费打样, 已对官方能力页核实）
  线宽 8mil (0.203mm)       最小 5mil, 留余量
  线距 6mil (0.152mm)       最小 5mil, 留余量
  过孔 18mil 盘 / 8mil 孔    官方: 2 层最小 0.2mm 孔 / 0.45mm 盘, 该组合不加价
                             环宽 (0.457-0.203)/2 = 0.127mm
  板边到铜 >= 12mil

三条踩过坑才有的结论（改这个文件前务必读）
  ① 障碍图必须"每个网络重建一次": 清成基线后把除自己以外所有铜重新标脏。
     只清自己焊盘本体不够 —— 焊盘外还留一圈墙, 线走不出焊盘;
     按带线距的外扩去清自己, 又会擦掉邻居的障碍, 产生隐性交叉短路。
  ② 障碍外扩必须把"新对象自身的半宽"算进去, 而且要按走线 / 过孔分开两张掩膜:
        走线掩膜 dilate = 已有铜半宽 + 线距 + 走线半宽
        过孔掩膜 dilate = 已有铜半宽 + 线距 + 过孔半径
     只按 (已有半宽 + 线距) 外扩, 实际落地间距只有 2mil 而不是 6mil。
  ③ 0.5mm 间距里相邻两焊盘之间只能过一条线, 所以 40P 座的扇出必须严格直出。
"""
import heapq
import json
import math
import os

HERE = os.path.dirname(os.path.abspath(__file__))
PLACE = os.path.join(HERE, "_pcb_place.json")
OUT = os.path.join(HERE, "_pcb_routes.json")

G = 4
TRACE_W = 8.0
# MIPI 差分线宽: 4 层 / L1->L2 = PP7628(0.21mm) / εr 4.4 时,
# 保持焊盘节距 19.685mil 直出 => W=10.0 / S=9.7 正好 100Ω (见 pcb_si.py)
MIPI_W = 10.0          # LCD/LCD2 列: 全直通零过孔, 10mil/9.7mil => 100Ω
MIPI_W_CAM = 9.0       # CAM 列: 必须换层, 9mil + 18mil 孔盘才放得下(19.7-4.5-9=6.2mil)


def is_mipi(net):
    """MIPI D-PHY / CSI-2 差分网络 (_P / _N 结尾的高速对)。"""
    if not net or not (net.endswith("_P") or net.endswith("_N")):
        return False
    return net.startswith(("LCD_D", "LCD_CLK", "LCD2_D", "LCD2_CLK", "CAM_D", "CAM_CLK"))


def w_of(net):
    """该网络的实际线宽。
    CAM 列的 13 个网络共用 19.685mil 焊盘节距, 10mil 线 + 18mil 孔盘需要 20mil
    间距(物理放不下), 所以 CAM 的 MIPI 用 9mil; LCD/LCD2 列全直通无过孔, 用 10mil。"""
    if net and net.startswith("CAM_"):
        return MIPI_W_CAM
    return MIPI_W if is_mipi(net) else TRACE_W
CLEAR = 6.0
VIA_PAD = 18.0
VIA_HOLE = 8.0
EDGE_CLEAR = 12.0
LAYER_T, LAYER_B = 1, 2

PAD_W = 11.8
PAD_L = 59.1
MECH_R = 26.0

LANE_STEP = 26.0                 # 通道间距: 过孔对过孔要 24mil, 取 26 留余量
DIL_T = CLEAR + TRACE_W / 2      # 走线掩膜额外外扩
DIL_V = CLEAR + VIA_PAD / 2      # 过孔掩膜额外外扩

VIA_COST = 90
BEND_COST = 8

DIRS = [(1, 0, 1.0), (-1, 0, 1.0), (0, 1, 1.0), (0, -1, 1.0),
        (1, 1, 1.4142), (1, -1, 1.4142), (-1, 1, 1.4142), (-1, -1, 1.4142)]


class Board:
    def __init__(self, bb):
        self.x0, self.y0, self.x1, self.y1 = bb["x0"], bb["y0"], bb["x1"], bb["y1"]
        self.nx = int(math.ceil((self.x1 - self.x0) / G)) + 1
        self.ny = int(math.ceil((self.y1 - self.y0) / G)) + 1
        n = self.nx * self.ny
        self.t = [bytearray(n) for _ in range(3)]     # 走线掩膜
        self.v = [bytearray(n) for _ in range(3)]     # 过孔掩膜

    def idx(self, ix, iy):
        return iy * self.nx + ix

    def xy(self, ix, iy):
        return self.x0 + ix * G, self.y0 + iy * G

    def tocell(self, x, y):
        return (int(round((x - self.x0) / G)), int(round((y - self.y0) / G)))

    def base(self):
        z = b"\x00" * (self.nx * self.ny)
        for L in (LAYER_T, LAYER_B):
            self.t[L][:] = z
            self.v[L][:] = z
        n = int(EDGE_CLEAR / G) + 1
        for L in (LAYER_T, LAYER_B):
            for buf in (self.t[L], self.v[L]):
                for iy in range(self.ny):
                    row = iy * self.nx
                    if iy < n or iy >= self.ny - n:
                        buf[row:row + self.nx] = b"\x01" * self.nx
                        continue
                    for ix in range(n):
                        buf[row + ix] = 1
                        buf[row + self.nx - 1 - ix] = 1

    # ---------------- 标记 ----------------
    def _rect(self, buf, x, y, hw, hh, dil):
        """只标"格心落在矩形内"的格子。
        若单纯按 tocell 取整后整块填充, 边界会向外多吃最多 2mil —— 在 0.5mm 间距里
        这 2mil 正好把焊盘之间 7.9mil 的缝堵死, 线就走不出来了(本项目实测踩过)。"""
        hw += dil
        hh += dil
        ix0, iy0 = self.tocell(x - hw, y - hh)
        ix1, iy1 = self.tocell(x + hw, y + hh)
        for iy in range(max(0, iy0), min(self.ny, iy1 + 1)):
            py = self.y0 + iy * G
            if abs(py - y) > hh:
                continue
            row = iy * self.nx
            for ix in range(max(0, ix0), min(self.nx, ix1 + 1)):
                if abs(self.x0 + ix * G - x) <= hw:
                    buf[row + ix] = 1

    def _circ(self, buf, x, y, r):
        ix0, iy0 = self.tocell(x - r, y - r)
        ix1, iy1 = self.tocell(x + r, y + r)
        r2 = r * r
        for iy in range(max(0, iy0), min(self.ny, iy1 + 1)):
            row = iy * self.nx
            py = self.y0 + iy * G
            dy2 = (py - y) ** 2
            for ix in range(max(0, ix0), min(self.nx, ix1 + 1)):
                px = self.x0 + ix * G
                if (px - x) ** 2 + dy2 <= r2:
                    buf[row + ix] = 1

    def mark_pad(self, x, y, w, l):
        """焊盘按真实矩形标记(w/l 取自实测, 机械定位盘是 78.7x66.9 大矩形而不是小圆)。
        走线掩膜只标焊盘所在层 —— 另一层的走线从焊盘正下方穿过是合法的,
        这能给 0.5mm 间距的列放开一大块空间; 过孔贯穿两层, 所以两层都要标。"""
        self._rect(self.t[LAYER_T], x, y, w / 2, l / 2, DIL_T)
        for L in (LAYER_T, LAYER_B):
            self._rect(self.v[L], x, y, w / 2, l / 2, DIL_V)

    def mark_trace(self, x1, y1, x2, y2, layer, half):
        n = max(2, int(math.hypot(x2 - x1, y2 - y1) / (G * 0.7)) + 1)
        for i in range(n + 1):
            f = i / n
            cx, cy = x1 + (x2 - x1) * f, y1 + (y2 - y1) * f
            self._circ(self.t[layer], cx, cy, half + DIL_T)
            self._circ(self.v[layer], cx, cy, half + DIL_V)

    def mark_via(self, x, y):
        for L in (LAYER_T, LAYER_B):
            self._circ(self.t[L], x, y, VIA_PAD / 2 + DIL_T)
            self._circ(self.v[L], x, y, VIA_PAD / 2 + DIL_V)


def astar(bd, start, goal, bbox, max_expand=700000):
    """8 方向 A*。用扁平数组存 g/parent, 比 dict[tuple] 快一个数量级。"""
    nx, ny, N = bd.nx, bd.ny, bd.nx * bd.ny
    sx, sy, sl = start
    gx, gy = goal[0], goal[1]
    bx0, by0, bx1, by1 = bbox
    INF = float("inf")
    gs = [INF] * (3 * N)
    par = [-1] * (3 * N)
    s0 = sl * N + sy * nx + sx
    gs[s0] = 0.0

    def h(ix, iy):
        dx, dy = abs(ix - gx), abs(iy - gy)
        return (dx + dy) - 0.5858 * min(dx, dy)

    openq = [(h(sx, sy), 0.0, sx, sy, sl)]
    expand = 0
    while openq:
        f, g, ix, iy, L = heapq.heappop(openq)
        k = L * N + iy * nx + ix
        if g > gs[k] + 1e-9:
            continue
        # 终点必须"格对 + 层对": 只判格会让路径停在目标格却停在另一层,
        # 结果焊盘(顶层)和走线(停在底层)不连通(本项目触摸 3 网就是这么栽的)。
        if ix == gx and iy == gy and (len(goal) < 3 or L == goal[2]):
            path = [(ix, iy, L)]
            cur = par[k]
            while cur >= 0:
                Lp = cur // N
                rem = cur % N
                path.append((rem % nx, rem // nx, Lp))
                cur = par[cur]
            path.reverse()
            return path
        expand += 1
        if expand > max_expand:
            return None
        pk = par[k]
        if pk >= 0:
            pL, prem = pk // N, pk % N
            pdx, pdy = ix - (prem % nx), iy - (prem // nx)
        else:
            pdx = pdy = 99
        tb = bd.t[L]
        base = g
        for dx, dy, c in DIRS:
            nx2, ny2 = ix + dx, iy + dy
            if nx2 < bx0 or nx2 > bx1 or ny2 < by0 or ny2 > by1:
                continue
            if tb[ny2 * nx + nx2]:
                continue
            if dx and dy and (tb[iy * nx + nx2] or tb[ny2 * nx + ix]):
                continue
            ng = base + c * G
            if (dx, dy) != (pdx, pdy):
                ng += BEND_COST
            kk = L * N + ny2 * nx + nx2
            if ng < gs[kk] - 1e-9:
                gs[kk] = ng
                par[kk] = k
                heapq.heappush(openq, (ng + h(nx2, ny2), ng, nx2, ny2, L))
        L2 = LAYER_B if L == LAYER_T else LAYER_T
        # 过孔贯穿两层: 必须同时对两层的过孔掩膜都干净, 只查目标层会漏掉源层的障碍
        if (not bd.v[L2][iy * nx + ix] and not bd.t[L2][iy * nx + ix]
                and not bd.v[L][iy * nx + ix] and not bd.t[L][iy * nx + ix]):
            ng = base + VIA_COST
            kk = L2 * N + iy * nx + ix
            if ng < gs[kk] - 1e-9:
                gs[kk] = ng
                par[kk] = k
                heapq.heappush(openq, (ng + h(ix, iy), ng, ix, iy, L2))
    return None


def _pt_seg_dist(px, py, x1, y1, x2, y2):
    dx, dy = x2 - x1, y2 - y1
    L2 = dx * dx + dy * dy
    if L2 == 0:
        return math.hypot(px - x1, py - y1)
    t = max(0.0, min(1.0, ((px - x1) * dx + (py - y1) * dy) / L2))
    return math.hypot(px - (x1 + t * dx), py - (y1 + t * dy))


def simplify(path):
    if not path:
        return []
    out, i = [], 0
    while i < len(path) - 1:
        j = i + 1
        dx = path[j][0] - path[i][0]
        dy = path[j][1] - path[i][1]
        while (j + 1 < len(path) and path[j + 1][2] == path[i][2]
               and path[j + 1][0] - path[j][0] == dx
               and path[j + 1][1] - path[j][1] == dy):
            j += 1
        out.append((path[i][0], path[i][1], path[j][0], path[j][1], path[i][2]))
        i = j
    return out


class Router:
    def __init__(self, plan):
        self.bb = plan["board"]
        self.bd = Board(plan["board"])
        self.pads = []
        for c in plan["columns"]:
            want = plan["pad_row_bot"] if c["row"] == "bot" else plan["pad_row_top"]
            for p in c["pads"]:
                self.pads.append({"net": p["net"], "x": p["x"], "y": p["y"],
                                  "des": c["des"], "row": c["row"], "col": c["col"],
                                  "w": p.get("w", 11.8), "l": p.get("l", 59.1),
                                  "mech": abs(p["y"] - want) > 1})
        self.segs, self.vias = [], []
        self.by_net = {}
        for p in self.pads:
            if p["net"] and not p["mech"]:
                self.by_net.setdefault(p["net"], []).append(p)

    def rebuild(self, exclude):
        bd = self.bd
        bd.base()
        for p in self.pads:
            if p["mech"]:
                bd.mark_pad(p["x"], p["y"], p["w"], p["l"])
            elif p["net"] != exclude:
                bd.mark_pad(p["x"], p["y"], p["w"], p["l"])
        for s in self.segs:
            if s["net"] != exclude:
                bd.mark_trace(s["x1"], s["y1"], s["x2"], s["y2"], s["layer"], s["w"] / 2)
        for v in self.vias:
            if v["net"] != exclude:
                bd.mark_via(v["x"], v["y"])

    def straight(self):
        cand = []
        for net, plist in self.by_net.items():
            for b in [p for p in plist if p["row"] == "bot"]:
                for t in [p for p in plist if p["row"] == "top"]:
                    if abs(b["x"] - t["x"]) < 1.2:
                        cand.append((net, b, t))
        cand.sort(key=lambda s: abs(s[1]["x"] - s[2]["x"]))
        ub, ut, ok = set(), set(), []
        for net, b, t in cand:
            kb, kt = (b["des"], round(b["x"], 1)), (t["des"], round(t["x"], 1))
            if kb in ub or kt in ut:
                continue
            ub.add(kb)
            ut.add(kt)
            ok.append((net, b, t))
            self.segs.append({"net": net, "layer": LAYER_T, "x1": b["x"], "y1": b["y"],
                              "x2": t["x"], "y2": t["y"],
                              "w": w_of(net), "kind": "straight"})
        return ok

    def gnd_farm(self):
        # 相邻 GND 焊盘只隔 19.685mil, 过孔等距排会踩"孔到孔 11.8mil"的线;
        # 交替错开 16mil 后孔距变成 sqrt(19.685^2+16^2)=25.4mil, 余量充足。
        for i, p in enumerate(self.by_net.get("GND", [])):
            STUB = 62.0 if i % 2 == 0 else 78.0
            yv = p["y"] - STUB if p["row"] == "bot" else p["y"] + STUB
            self.segs.append({"net": "GND", "layer": LAYER_T, "x1": p["x"], "y1": p["y"],
                              "x2": p["x"], "y2": yv, "w": TRACE_W, "kind": "gndstub"})
            self.vias.append({"net": "GND", "x": p["x"], "y": yv, "kind": "gnd"})

    def gnd_spine(self, bb):
        """GND 主干: 板子上下标识带各一条 20mil 底层铜条, 两端用 20mil 立杆连通。
        桥接环境建不出覆铜图元(多边形类原语全部创建失败), 因此用"粗走线主干"实现
        地网络 —— 每颗 GND 焊盘的过孔正好落在主干上, 连通性等价于铺铜, 只是没有整片参考面。
        主干走在焊盘行之外的空带里, 不和任何信号铜冲突。"""
        W = 30.0
        gv = [v for v in self.vias if v.get("kind") == "gnd"]
        if len(gv) < 4:
            return 0
        # 过孔按上下两排各错开 16mil, 所以要按"排"聚类再取中心线,
        # 不能按某个精确 y 去筛 —— 主干比错位幅度宽(30mil > 16mil), 能盖住两只孔。
        ymid = (min(v["y"] for v in gv) + max(v["y"] for v in gv)) / 2.0
        bot = [v for v in gv if v["y"] < ymid]
        top = [v for v in gv if v["y"] >= ymid]
        n = 0
        for grp in (bot, top):
            if not grp:
                continue
            yy = sum(v["y"] for v in grp) / len(grp)
            xa, xb = bb["x0"] + 30.0, bb["x1"] - 30.0
            self._emit("GND", LAYER_B, xa, yy, xb, yy, "gndspine")
            self.segs[-1]["w"] = W
            n += 1
            grp_y = yy
        ys = (sum(v["y"] for v in bot) / len(bot), sum(v["y"] for v in top) / len(top))
        y_lo, y_hi = ys   # 与主干使用的 yy 完全一致, 保证立杆端点正好落在主干端点上
        for xl in (bb["x0"] + 30.0, bb["x1"] - 30.0):
            self._emit("GND", LAYER_B, xl, y_lo, xl, y_hi, "gndlink")
            self.segs[-1]["w"] = W
            n += 1
        return n

    # ---------------------------------------------------------------- 确定性总线布线
    def pads_of(self, des, row):
        return [p for p in self.pads if p["des"] == des and p["row"] == row and not p["mech"]]

    def _emit(self, net, layer, x1, y1, x2, y2, kind):
        if abs(x1 - x2) < 0.01 and abs(y1 - y2) < 0.01:
            return
        self.segs.append({"net": net, "layer": layer, "x1": x1, "y1": y1,
                          "x2": x2, "y2": y2,
                          "w": w_of(net), "kind": kind})

    def _emit_w(self, net, layer, x1, y1, x2, y2, kind, w):
        """指定线宽的落盘（MIPI 在过孔附近要收窄）。"""
        if abs(x1 - x2) < 0.01 and abs(y1 - y2) < 0.01:
            return
        self.segs.append({"net": net, "layer": layer, "x1": x1, "y1": y1,
                          "x2": x2, "y2": y2, "w": w, "kind": kind})

    def _via(self, net, x, y, kind):
        if any(abs(x - v["x"]) < 0.01 and abs(y - v["y"]) < 0.01 for v in self.vias):
            return
        self.vias.append({"net": net, "x": x, "y": y, "kind": kind})

    def lane_pairs(self, pairs, y0, step, label):
        """下排焊盘 → 上排焊盘, 每根线独享一条底层水平通道。

        通道高度约束(唯一需要小心的地方):
          某网络的"上端竖直段"占 x_t, 若 x_t 恰好也是另一根线的"下端竖直段" x_b,
          两段都在顶层, 且分别覆盖 [y_i, y_top] 与 [y_bot, y_j] —— 只有 y_i > y_j 才不重叠。
          据此建图做拓扑排序即可一次排好, 且所有网络竖直段总长恒为行距(天然等长)。

        碰到环(几根线必须互相交换顺序, 这套拓扑无解)时, 自动把"约束最多"的那根摘出来
        交给 A* 兜底, 剩下的继续走通道 —— 比整组放弃好得多(触摸列 5 根就是这么处理的)。
        """
        pairs = list(pairs)
        dropped = []

        def build(ps):
            n = len(ps)
            adj = [[] for _ in range(n)]
            for i, (_, pb_i, pt_i) in enumerate(ps):
                for j, (_, pb_j, _pt_j) in enumerate(ps):
                    if i != j and abs(pt_i["x"] - pb_j["x"]) < 1.5:
                        adj[j].append(i)      # i 必须排在 j 之上
            return adj

        def topo(adj):
            n = len(adj)
            indeg = [0] * n
            for i in range(n):
                for k in adj[i]:
                    indeg[k] += 1
            order, stack = [], [i for i in range(n) if indeg[i] == 0]
            while stack:
                u = stack.pop(0)
                order.append(u)
                for k in adj[u]:
                    indeg[k] -= 1
                    if indeg[k] == 0:
                        stack.append(k)
            return order if len(order) == n else None

        while True:
            if not pairs:
                return True, dropped
            adj = build(pairs)
            order = topo(adj)
            if order is not None:
                break
            deg = [len(adj[i]) + sum(1 for a in adj for k in a if k == i) for i in range(len(pairs))]
            victim = deg.index(max(deg))
            dropped.append(pairs.pop(victim)[0])

        rank = {u: r for r, u in enumerate(order)}
        for i, (net, pb, pt) in enumerate(pairs):
            y = y0 + rank[i] * step
            # CAM 的 MIPI 用 9mil(见 w_of), 与 18mil 孔盘仍有 6.2mil 间距, 无需颈缩
            self._emit(net, LAYER_T, pb["x"], pb["y"], pb["x"], y, label)
            self._via(net, pb["x"], y, label)
            self._emit(net, LAYER_B, pb["x"], y, pt["x"], y, label)
            self._via(net, pt["x"], y, label)
            self._emit(net, LAYER_T, pt["x"], y, pt["x"], pt["y"], label)
        return True, dropped

    def bus_join(self, items, y0, step, label):
        """两列之间同名网络的并联: 竖直段已由直通布线做好, 这里只补底层水平段。
        items: [(net, x_left, x_right)]"""
        items = sorted(items, key=lambda t: t[1])
        for i, (net, xl, xr) in enumerate(items):
            y = y0 + i * step
            self._via(net, xl, y, label)
            self._emit(net, LAYER_B, xl, y, xr, y, label)
            self._via(net, xr, y, label)
        return len(items)

    def clusters(self, net):
        """把同网的焊盘按"铜皮串起来的链"合并成连通簇。
        必须按图形连通性做并查集 —— 只看单条线段两端是否都是焊盘是不够的,
        三段式的通道布线(焊盘→竖直→水平→竖直→焊盘)中间跨了好几条线段。"""
        plist = self.by_net[net]
        par = {}

        def key_pt(x, y):
            return ("P", round(x), round(y))

        def key_pad(p):
            return ("D", p["des"], round(p["x"], 1))

        def find(k):
            par.setdefault(k, k)
            while par[k] != k:
                par[k] = par[par[k]]
                k = par[k]
            return k

        def union(a, b):
            ra, rb = find(a), find(b)
            if ra != rb:
                par[rb] = ra

        for p in plist:
            find(key_pad(p))
        for s in self.segs:
            if s["net"] != net:
                continue
            ka, kb = key_pt(s["x1"], s["y1"]), key_pt(s["x2"], s["y2"])
            union(ka, kb)
            for p in plist:
                for (sx, sy) in ((s["x1"], s["y1"]), (s["x2"], s["y2"])):
                    if abs(sx - p["x"]) < 1.5 and abs(sy - p["y"]) < 1.5:
                        union(key_pad(p), ka)
        # 过孔打在既有走线中间(T 型分支)也算连通 —— 只认端点重合会漏掉这种连接
        mysegs = [s for s in self.segs if s["net"] == net]
        for v in self.vias:
            if v["net"] != net:
                continue
            kv = key_pt(v["x"], v["y"])
            for s in mysegs:
                if _pt_seg_dist(v["x"], v["y"], s["x1"], s["y1"], s["x2"], s["y2"]) < 1.5:
                    union(kv, key_pt(s["x1"], s["y1"]))
        # 线段端点落在另一条线段上, 同样算连通
        for s in mysegs:
            for (sx, sy) in ((s["x1"], s["y1"]), (s["x2"], s["y2"])):
                for t in mysegs:
                    if t is s:
                        continue
                    if _pt_seg_dist(sx, sy, t["x1"], t["y1"], t["x2"], t["y2"]) < 1.5:
                        union(key_pt(sx, sy), key_pt(t["x1"], t["y1"]))
        grp = {}
        for p in plist:
            grp.setdefault(find(key_pad(p)), []).append(p)
        return list(grp.values())

    def adjacent_bridges(self):
        """同一排里"紧挨着且同网络"的焊盘直接短接。
        0.5mm 间距下相邻焊盘之间只剩 7.9mil 裸区, 走线过不去也无需过去 ——
        直接在焊盘行高度拉一段短线把它们连起来是最干净的做法(同网, 无间距问题)。"""
        n = 0
        for net, plist in self.by_net.items():
            for row in ("bot", "top"):
                ps = sorted([p for p in plist if p["row"] == row], key=lambda p: p["x"])
                for a, b in zip(ps, ps[1:]):
                    if b["x"] - a["x"] < 25.0:
                        self._emit(net, LAYER_T, a["x"], a["y"], b["x"], b["y"], "bridge")
                        n += 1
        return n

    def extend_ends(self, ext_max=20.0, margin=1.0):
        """把所有"恰好停在焊盘中心"的线端再往里延长一点, 让它穿过焊盘中心。

        实测(2026-10-26): 线端精确落在焊盘中心时, EDA 的连通性判定认为"没连上",
        整块板的 net 全部报 Connection Error(144 条), 而几何上明明重合。
        把线端沿自身方向再推进 12mil(仍在焊盘铜皮内)后, 该网络的错误立刻归零。
        延长量按焊盘实际尺寸裁剪, 保证不出版图、不引入任何新的间距问题。
        """
        padmap = {}
        for p in self.pads:
            padmap[(round(p["x"], 1), round(p["y"], 1))] = p
        n = 0
        for s in self.segs:
            for which in (1, 2):
                if which == 1:
                    x, y, ox, oy = s["x1"], s["y1"], s["x2"], s["y2"]
                else:
                    x, y, ox, oy = s["x2"], s["y2"], s["x1"], s["y1"]
                p = padmap.get((round(x, 1), round(y, 1)))
                if not p:
                    continue
                dx, dy = x - ox, y - oy
                L = math.hypot(dx, dy)
                if L < 1e-6:
                    continue
                ux, uy = dx / L, dy / L
                hw, hh = p["w"] / 2.0 - margin, p["l"] / 2.0 - margin
                if abs(uy) < 0.3:
                    # 横向进线不做延长: 沿 x 推进会顶到相邻焊盘的 6mil 线。
                    # 这类端点的连通问题改由"把 A* 起终点直接放到焊盘内侧 20mil"解决
                    # (见 route 里 s_adj / g_adj), 从源头保证最后一段是竖直的。
                    continue
                tx = hw / abs(ux) if abs(ux) > 1e-9 else 1e9
                ty = hh / abs(uy) if abs(uy) > 1e-9 else 1e9
                ext = min(ext_max, min(tx, ty) - margin)
                if ext <= 0.2:
                    continue
                nx2, ny2 = x + ux * ext, y + uy * ext
                if which == 1:
                    s["x1"], s["y1"] = nx2, ny2
                else:
                    s["x2"], s["y2"] = nx2, ny2
                n += 1
        return n

    def anchor_stubs(self, half=25.0):
        """给每个"有走线接入"的焊盘补一条贯穿焊盘中心的竖直锚线段。

        实测: EDA 的连通引擎对"走线端点落在焊盘中心/落在另一段铜中间"这两种情况
        判不连通(整板 144 条 Connection Error, 几何上却完全重合)。
        补一段 (x, y-half)-(x, y+half) 的锚线后, 它同时压住焊盘中心区和接入走线的端点,
        连通性立刻成立。锚线完全落在焊盘铜皮内(焊盘长 59.1, half=25), 不产生任何新间距。
        """
        padmap = {}
        for p in self.pads:
            padmap[(round(p["x"], 1), round(p["y"], 1))] = p
        touched = set()
        for s in self.segs:
            for (x, y) in ((s["x1"], s["y1"]), (s["x2"], s["y2"])):
                k = (round(x, 1), round(y, 1))
                if k in padmap:
                    touched.add(k)
                else:
                    for kk, p in padmap.items():
                        if abs(x - p["x"]) < 26 and abs(y - p["y"]) < 26:
                            touched.add(kk)
        n = 0
        for k in touched:
            p = padmap[k]
            if not p["net"]:
                continue          # 空网焊盘(NC/定位盘)不补, 否则会造出无网走线
            self._emit(p["net"], LAYER_T, p["x"], p["y"] - half, p["x"], p["y"] + half, "anchor")
            n += 1
        return n

    def route(self):
        straight_ok = self.straight()
        self.gnd_farm()
        notes = ["GND 主干 %d 段" % self.gnd_spine(self.bb)]
        notes.append("相邻同网焊盘桥接 %d 处" % self.adjacent_bridges())

        def pad(des, row, net=None):
            for p in self.pads:
                if p["des"] == des and p["row"] == row and not p["mech"]:
                    if net is None or p["net"] == net:
                        return p
            return None

        # ---- 1) 摄像头列: 40P→24P 大乱序, 走通道化两层布线
        cam = []
        for net in sorted(self.by_net):
            if net == "GND" or not net.startswith("CAM_"):
                continue
            pb, pt = pad("FPC6", "bot", net), pad("FPC1", "top", net)
            if pb and pt:
                cam.append((net, pb, pt))
        ok, dropped = self.lane_pairs(cam, 800.0, LANE_STEP, "cam")
        notes.append("摄像头列 %d 根走通道, 成环摘出 %d 根: %s"
                     % (len(cam), len(dropped), dropped or "无"))

        # ---- 2) 触摸 6P 对
        tp = []
        for net in sorted(self.by_net):
            if net == "GND" or not net.startswith("TP_"):
                continue
            pb, pt = pad("FPC3", "bot", net), pad("FPC4", "top", net)
            if pb and pt:
                tp.append((net, pb, pt))
        ok2, dropped2 = self.lane_pairs(tp, 800.0, LANE_STEP, "tp")
        notes.append("触摸列 %d 根走通道, 成环摘出 %d 根交 A*: %s"
                     % (len(tp), len(dropped2), dropped2 or "无"))

        # ---- 3) 背光 6P → FPC8 背光脚
        bl = []
        for net in ("BL_12V", "BL_PWM"):
            pt_list = [p for p in self.pads if p["des"] == "FPC8" and p["row"] == "top"
                       and p["net"] == net and not p["mech"]]
            pb_list = [p for p in self.pads if p["des"] == "FPC9" and p["row"] == "bot"
                       and p["net"] == net and not p["mech"]]
            pt_list.sort(key=lambda p: p["x"])
            pb_list.sort(key=lambda p: p["x"])
            for pb, pt in zip(pb_list, pt_list):
                bl.append((net, pb, pt))
        ok3, dropped3 = self.lane_pairs(bl, 800.0, LANE_STEP, "bl")
        notes.append("背光 %d 根走通道, 成环摘出 %d 根: %s"
                     % (len(bl), len(dropped3), dropped3 or "无"))

        for s in notes:
            print("  " + s, flush=True)

        edges = []
        for net, plist in self.by_net.items():
            if net == "GND" or len(plist) < 2:
                continue
            cl = self.clusters(net)
            tree, rest = [cl[0]], cl[1:]
            while rest:
                best = None
                for t in tree:
                    for c in rest:
                        for p in t:
                            for q in c:
                                d = abs(p["x"] - q["x"]) + abs(p["y"] - q["y"])
                                if best is None or d < best[0]:
                                    best = (d, c, p, q)
                d, c, p, q = best
                edges.append((net, p, q))
                tree.append(c)
                rest.remove(c)

        def span(e):
            return abs(e[1]["x"] - e[2]["x"]) + abs(e[1]["y"] - e[2]["y"])
        edges.sort(key=lambda e: (0 if span(e) < 80 else 1, span(e)))

        failed = []
        total = len(edges)
        import time as _t
        t0 = _t.time()
        for ei, (net, p, q) in enumerate(edges):
            self.rebuild(net)
            def inset(pad):
                sgn = -1.0 if pad["row"] == "bot" else 1.0
                return pad["x"], pad["y"] + sgn * 20.0
            sp_, sq_ = inset(p), inset(q)
            s = self.bd.tocell(*sp_) + (LAYER_T,)
            gc = self.bd.tocell(*sq_)
            sp = span((net, p, q))
            mg = max(600.0, sp * 0.6)
            c0 = self.bd.tocell(min(p["x"], q["x"]) - mg, min(p["y"], q["y"]) - mg)
            c1 = self.bd.tocell(max(p["x"], q["x"]) + mg, max(p["y"], q["y"]) + mg)
            bbox = (max(0, c0[0]), max(0, c0[1]),
                    min(self.bd.nx - 1, c1[0]), min(self.bd.ny - 1, c1[1]))
            path = astar(self.bd, s, (gc[0], gc[1], LAYER_T), bbox)
            if not path:
                path = astar(self.bd, s, (gc[0], gc[1], LAYER_T),
                             (0, 0, self.bd.nx - 1, self.bd.ny - 1))
            if not path:
                failed.append((net, p["des"], round(p["x"], 1), q["des"], round(q["x"], 1)))
                print("  [%2d/%2d] %-12s 失败 (跨度 %.0f)  %5.1fs" % (
                    ei + 1, total, net, sp, _t.time() - t0), flush=True)
                continue
            for (x1, y1, x2, y2, L) in simplify(path):
                px1, py1 = self.bd.xy(x1, y1)
                px2, py2 = self.bd.xy(x2, y2)
                if abs(px1 - px2) < 0.01 and abs(py1 - py2) < 0.01:
                    continue
                self.segs.append({"net": net, "layer": L, "x1": px1, "y1": py1,
                                  "x2": px2, "y2": py2, "w": TRACE_W, "kind": "route"})
            # A* 端点是栅格点, 和焊盘中心会差 1~2mil; 补一小段接到焊盘精确坐标,
            # 否则连通引擎会把"端点略偏"的这段判成孤立(实测 3 个触摸网络各差 1.2mil)。
            for (ax, ay), (bx, by, bL) in (((path[0][0], path[0][1]), None),) if False else ():
                pass
            if not (abs(self.bd.xy(*path[0][:2])[0] - sp_[0]) < 0.01
                    and abs(self.bd.xy(*path[0][:2])[1] - sp_[1]) < 0.01):
                self._emit(net, LAYER_T, self.bd.xy(*path[0][:2])[0], self.bd.xy(*path[0][:2])[1],
                           sp_[0], sp_[1], "route")
                self._emit(net, LAYER_T, sp_[0], sp_[1], sp_[0], sp_[1], "route")
            lx, ly = self.bd.xy(*path[-1][:2])
            if not (abs(lx - sq_[0]) < 0.01 and abs(ly - sq_[1]) < 0.01):
                self._emit(net, path[-1][2], lx, ly, sq_[0], sq_[1], "route")
            for i in range(1, len(path)):
                if path[i][2] != path[i - 1][2]:
                    vx, vy = self.bd.xy(path[i][0], path[i][1])
                    if any(abs(vx - e["x"]) < 0.01 and abs(vy - e["y"]) < 0.01 for e in self.vias):
                        continue
                    self.vias.append({"net": net, "x": vx, "y": vy, "kind": "route"})
            print("  [%2d/%2d] %-12s %3d 段 跨度%4.0f  %5.1fs" % (
                ei + 1, total, net, len(simplify(path)), sp, _t.time() - t0), flush=True)
        print("  焊盘穿入处理 %d 处线端" % self.extend_ends(), flush=True)
        print("  焊盘锚线段 %d 条" % self.anchor_stubs(), flush=True)
        return straight_ok, failed


def main():
    plan = json.load(open(PLACE, encoding="utf-8"))
    r = Router(plan)
    straight_ok, failed = r.route()
    out = {"segs": r.segs, "vias": r.vias,
           "stats": {"segs": len(r.segs), "vias": len(r.vias),
                     "straight": len(straight_ok),
                     "gnd_via": sum(1 for v in r.vias if v.get("kind") == "gnd"),
                     "failed": failed}}
    with open(OUT, "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False, indent=1)
    print("直通 %d, 线段 %d, 过孔 %d (GND %d)" % (
        len(straight_ok), len(r.segs), len(r.vias), out["stats"]["gnd_via"]))
    if failed:
        print("!! 未布通 %d 处" % len(failed))
        for f in failed[:20]:
            print("   ", f)
    else:
        print("全部网络布通")
    return out


if __name__ == "__main__":
    main()
