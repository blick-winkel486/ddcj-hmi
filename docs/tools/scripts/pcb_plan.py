# -*- coding: utf-8 -*-
"""转接板 PCB 布局规划器
输入: _pcb_comps.json (原理图导入 PCB 后的实测焊盘几何, rot=0, 单位 mil)
输出: _pcb_place.json  (每个座的板面原点/旋转 + 预测焊盘绝对坐标 + 网络)

坐标约定
--------
板面坐标系 y 向上, 单位 mil, 原点在板左下角外扩处。
旋转变换(实测):  rot=0   -> pad = (X + dx, Y + dy)
                 rot=180 -> pad = (X - dx, Y - dy)
网络随物理位置移动, 焊盘编号会被 EDA 重排, 故全程按 net 名跟踪。
"""
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "_pcb_comps.json")
ACTUAL = os.path.join(HERE, "_pcb_pads_actual.json")
OUT = os.path.join(HERE, "_pcb_place.json")

# ---------------------------------------------------------------- 板框与行位
BOARD = {"x0": 0.0, "y0": 520.0, "x1": 3780.0, "y1": 1760.0}

PAD_ROW_BOT = 640.0      # 底排出线焊盘行 y
PAD_ROW_TOP = 1640.0     # 顶排出线焊盘行 y
DY_PAD = 51.1            # rot=0 时焊盘行相对元件原点的 y 偏移

Y_ORIGIN_BOT = PAD_ROW_BOT + DY_PAD   # 底排(rot=180) 元件原点
Y_ORIGIN_TOP = PAD_ROW_TOP - DY_PAD   # 顶排(rot=0)   元件原点

# 列布局: (x 原点, 角色说明)
# 列序原则
#   1. 共用同一组 DSI 网络的四只 40P 座, LCD1/LCD2 必须相邻 —— 并联母线才短;
#   2. 背光 6P 紧挨 LCD2 —— 它只和 FPC8 的背光脚相连, 不能跨过别的列;
#   3. 摄像头 40→24 的引脚映射是"大乱序", 无法直通, 单独放在最右侧自成一体。
COLUMNS = [
    ("TP",   220.0,  "触摸 6P 对 (开发板 I2C ↔ GT911)"),
    ("LCD1", 886.0,  "屏方案1 40P 直连 (MIPI_VLED 经 40P 走背光)"),
    ("LCD2", 1889.0, "屏方案2 40P (背光脚改独立 6P)"),
    ("BL",   2554.0, "背光独立 6P"),
    ("CAM",  3222.0, "摄像头 40P→24P (GC2053)"),
]

# 每个座的落位: designator -> (列, 排)
PLACE = {
    "FPC3": ("TP",   "bot"),
    "FPC4": ("TP",   "top"),
    "FPC2": ("LCD1", "bot"),
    "FPC5": ("LCD1", "top"),
    "FPC6": ("CAM",  "bot"),
    "FPC1": ("CAM",  "top"),
    "FPC7": ("LCD2", "bot"),
    "FPC8": ("LCD2", "top"),
    "FPC9": ("BL",   "bot"),
}

DX_OF_COL = {c[0]: c[1] for c in COLUMNS}


def load():
    with open(SRC, encoding="utf-8") as f:
        return json.load(f)


def main():
    data = load()
    comps = {c["des"]: c for c in data["comps"]}
    # 若已从 EDA 回读过"落位后的真实焊盘偏移", 优先用它 —— 精度一致才能保证
    # 后面布线端点正好落在焊盘上、线距不被 0.5mil 的取整误差吃掉。
    exact = {}
    if os.path.exists(ACTUAL):
        with open(ACTUAL, encoding="utf-8") as f:
            exact = json.load(f)
    cols = []

    for des, (col, row) in PLACE.items():
        c = comps[des]
        X = DX_OF_COL[col]
        rot = 180 if row == "bot" else 0
        Y = Y_ORIGIN_BOT if row == "bot" else Y_ORIGIN_TOP
        pads = []
        if des in exact and exact[des]["rot"] == rot:
            for p in exact[des]["pads"]:
                if rot == 180:
                    px, py = X - p["dx"], Y - p["dy"]
                else:
                    px, py = X + p["dx"], Y + p["dy"]
                pads.append({"x": round(px, 3), "y": round(py, 3), "net": p["net"],
                             "w": p.get("w", 11.8), "l": p.get("l", 59.1)})
        else:
            for p in c["pads"]:
                dx = p["x"] - c["x"]
                dy = p["y"] - c["y"]
                if rot == 180:
                    px, py = X - dx, Y - dy
                else:
                    px, py = X + dx, Y + dy
                pads.append({"x": round(px, 2), "y": round(py, 2), "net": p["net"],
                             "w": 11.8, "l": 59.1})
        cols.append({
            "des": des, "col": col, "row": row, "rot": rot,
            "origin": [round(X, 2), round(Y, 2)],
            "npads": len(pads), "pads": pads,
        })

    # 自校验: 焊盘行 y 必须精确落在 700 / 1400
    for c in cols:
        row = [p for p in c["pads"] if abs(p["y"] - PAD_ROW_BOT) < 3 or abs(p["y"] - PAD_ROW_TOP) < 3]
        want = PAD_ROW_BOT if c["row"] == "bot" else PAD_ROW_TOP
        bad = [p for p in row if abs(p["y"] - want) > 1.0]
        assert len(row) >= 6, (c["des"], len(row))
        assert not bad, (c["des"], bad[:3])

    # 同排列器件 x 区间不能重叠(按 40P/24P/6P 保守外形)
    HALF = {26: 0, 24: 310.0, 42: 481.0, 8: 146.0}
    nn = {c["des"]: len(c["pads"]) for c in cols}
    for row in ("bot", "top"):
        seq = sorted([c for c in cols if c["row"] == row], key=lambda c: c["origin"][0])
        for a, b in zip(seq, seq[1:]):
            ha, hb = HALF[nn[a["des"]]], HALF[nn[b["des"]]]
            gap = (b["origin"][0] - hb) - (a["origin"][0] + ha)
            assert gap > 20, ("同排外形重叠", a["des"], b["des"], round(gap, 1))

    # 板框覆盖所有焊盘(留 40mil 边距)
    xs = [p["x"] for c in cols for p in c["pads"]]
    ys = [p["y"] for c in cols for p in c["pads"]]
    assert min(xs) > BOARD["x0"] + 40, min(xs)
    assert max(xs) < BOARD["x1"] - 40, max(xs)
    assert min(ys) > BOARD["y0"] + 40, min(ys)
    assert max(ys) < BOARD["y1"] - 40, max(ys)

    # 网络清单
    nets = {}
    for c in cols:
        for p in c["pads"]:
            if p["net"]:
                nets.setdefault(p["net"], []).append((c["des"], p["x"], p["y"]))

    out = {
        "board": BOARD,
        "board_mm": [round((BOARD["x1"] - BOARD["x0"]) / 39.3701, 2),
                     round((BOARD["y1"] - BOARD["y0"]) / 39.3701, 2)],
        "pad_row_bot": PAD_ROW_BOT, "pad_row_top": PAD_ROW_TOP,
        "columns": cols,
        "nets": {k: v for k, v in sorted(nets.items())},
        "net_count": len(nets),
    }
    with open(OUT, "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False, indent=1)
    return out


if __name__ == "__main__":
    o = main()
    print("板框 %.2f x %.2f mm  (%.1f x %.1f mil)" % (
        o["board_mm"][0], o["board_mm"][1],
        o["board"]["x1"] - o["board"]["x0"], o["board"]["y1"] - o["board"]["y0"]))
    print("网络数 %d, 器件数 %d, 焊盘数 %d" % (
        o["net_count"], len(o["columns"]), sum(c["npads"] for c in o["columns"])))
    for c in o["columns"]:
        print("  %-5s %-5s %-4s rot=%-3d origin=(%7.1f,%7.1f) pads=%2d" % (
            c["des"], c["col"], c["row"], c["rot"], c["origin"][0], c["origin"][1], c["npads"]))
    print("\n== 各网络焊盘数 ==")
    for n, v in o["nets"].items():
        print("  %-12s %2d  %s" % (n, len(v), ",".join(x[0] for x in v)))
    print("\n布局自校验全部通过 -> " + OUT)
