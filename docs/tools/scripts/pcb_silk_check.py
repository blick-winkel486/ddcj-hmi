# -*- coding: utf-8 -*-
"""丝印几何自校验 —— 重点查「会不会被装上去的元器件压住」。

为什么要算而不用肉眼看：
  整板截图里 40mil 的字只有十几个像素，压没压焊盘、离本体多少余量根本分辨不出来。

★ 三条 SoC 之外的规矩
----------------------
1. **本体外框 = 该器件所有焊盘的并集向外扩 BODY_MARGIN(40mil)**。
   塑壳一定比最外一排焊盘更往外探（这里的封装最后一排就是两个大固定焊盘），
   所以不能只按焊盘判 —— 上一版就是只查焊盘、没查本体，结果丝印被座子压住。
2. 丝印到本体外框**再留 ≥ BODY_CLEAR(25mil)**：记 (adsorption) 生产AA精度吸附 机器的丝印套印误差 ≈ ±6mil，
   贴片本体位置公差再吃掉十几 mil，25mil 才敢放心。
3. **过孔要查全部**（上一版只查了 GND 地过孔 56 个，漏了走线通道里的 42 个换层孔）。

数据源：`_pcb_geo_live.json`（由 EDA 实时读回，见 `_pcb_geo` 导出流程）

文字包围盒估算（保守取大）：
  中文按 1.0×字号 宽，ASCII 按 0.62×字号 宽，高度取 1.15×字号（含上下留白）
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

HERE = os.path.dirname(os.path.abspath(__file__))
GEO = os.path.join(HERE, "_pcb_geo_live.json")

BODY_MARGIN = 40.0     # 焊盘并集 → 本体外框 的外扩量
BODY_CLEAR = 25.0      # 丝印到本体外框的最小间距
BOARD_CLEAR = 8.0      # 丝印到板边的最小间距


def text_bbox(text, x, y, fs):
    w = 0.0
    for ch in text:
        w += fs * (1.0 if ord(ch) > 0x2000 else 0.62)
    h = fs * 1.15
    return (x - w / 2, y - h / 2, x + w / 2, y + h / 2)


def gap(a, b):
    """两矩形的最小间距；相交则为负（返回相交的绝对深度）。"""
    dx = max(a[0] - b[2], b[0] - a[2])
    dy = max(a[1] - b[3], b[1] - a[3])
    if dx < 0 and dy < 0:
        return -min(-dx, -dy)
    return max(dx, dy)


def main():
    import pcb_silk

    with open(GEO, encoding="utf-8") as f:
        geo = json.load(f)

    xs, ys = [], []
    for a, b, c, d in geo["outline"]:
        xs += [a, c]
        ys += [b, d]
    bb = (min(xs), min(ys), max(xs), max(ys))

    pads, bodies = [], []
    for comp in geo["comps"]:
        u = comp["union"]
        for p in comp["pads"]:
            pads.append((comp["des"], p["net"], tuple(p["b"])))
        bodies.append((comp["des"], (u[0] - BODY_MARGIN, u[1] - BODY_MARGIN,
                                     u[2] + BODY_MARGIN, u[3] + BODY_MARGIN)))

    vias = [((v["x"], v["y"]), max(v["d"] or 18.0, 18.0) / 2.0) for v in geo["vias"]]

    problems, rows = [], []
    boxes = []
    for (text, x, y, fs, lw) in pcb_silk.TEXTS:
        tb = text_bbox(text, x, y, fs)
        boxes.append((text, tb))

        # 1) 距板边
        d_board = min(tb[0] - bb[0], bb[2] - tb[2], tb[1] - bb[1], bb[3] - tb[3])
        if d_board < BOARD_CLEAR:
            problems.append(("距板边不足", text, "%.1f mil < %.0f" % (d_board, BOARD_CLEAR)))

        # 2) 压焊盘（绝对禁止）
        worst = None
        for des, net, pb in pads:
            d = gap(tb, pb)
            if d < 0 and (worst is None or d < worst[0]):
                worst = (d, des, net)
        if worst:
            problems.append(("压焊盘", text, "%s net=%s 重叠 %.1f mil" % (worst[1], worst[2] or "NC", -worst[0])))

        # 3) 压过孔（绝对禁止）
        for (vx, vy), r in vias:
            vb = (vx - r, vy - r, vx + r, vy + r)
            d = gap(tb, vb)
            if d < 0:
                problems.append(("压过孔", text, "(%.0f,%.0f) 重叠 %.1f mil" % (vx, vy, -d)))
                break

        # 4) ★ 离元器件本体够不够远
        near = None
        for des, body in bodies:
            d = gap(tb, body)
            if near is None or d < near[0]:
                near = (d, des)
        rows.append((text, near[0], near[1]))
        if near[0] < BODY_CLEAR:
            problems.append(("压/贴本体", text, "距 %s 本体 %.1f mil < %.0f" % (near[1], near[0], BODY_CLEAR)))

    # 5) 文字互相重叠
    for i in range(len(boxes)):
        for j in range(i + 1, len(boxes)):
            d = gap(boxes[i][1], boxes[j][1])
            if d < 0:
                problems.append(("文字重叠", boxes[i][0], "与「%s」重叠 %.1f mil" % (boxes[j][0], -d)))

    print("板框 %.0f x %.0f mil ｜ 焊盘 %d ｜ 过孔 %d（全部） ｜ 本体 %d"
          % (bb[2] - bb[0], bb[3] - bb[1], len(pads), len(vias), len(bodies)))
    print("本体外框 = 焊盘并集 +%.0f mil，要求丝印再留 >=%.0f mil\n" % (BODY_MARGIN, BODY_CLEAR))
    print("每条丝印到最近元器件本体的余量：")
    for text, d, des in rows:
        flag = "OK " if d >= BODY_CLEAR else "!! "
        print("  %s%-22s %6.1f mil   最近: %s" % (flag, text, d, des))

    print()
    if not problems:
        print("结论: PASS —— 无压焊盘 / 无压过孔 / 无出框 / 无重叠 / 本体余量均达标")
        return 0
    print("发现 %d 处问题:" % len(problems))
    for kind, t, detail in problems:
        print("  [%-6s] %-22s %s" % (kind, t, detail))
    print()
    print("结论: FAIL")
    return 1


if __name__ == "__main__":
    sys.exit(main())
