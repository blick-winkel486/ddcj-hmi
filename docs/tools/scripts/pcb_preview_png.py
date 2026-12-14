# -*- coding: utf-8 -*-
"""PCB 布线预览渲染器: 读 _pcb_place.json + _pcb_routes.json, 输出 PNG (纯标准库)

用途: 在没有 EDA 图形界面的情况下目视检查布局与布线质量,
      比截图更可控, 也方便后续对比迭代版本。
"""
import json
import os
import struct
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
PAD_W, PAD_L = 11.8, 59.1
VIA_R = 9.0
MECH_R = 26.0
SCALE = 0.5          # px / mil


class Canvas:
    def __init__(self, w, h, bg=(10, 26, 18)):
        self.w, self.h = w, h
        self.px = bytearray()
        r, g, b = bg
        row = bytes([r, g, b]) * w
        self.px = bytearray(row * h)

    def _put(self, x, y, c):
        if 0 <= x < self.w and 0 <= y < self.h:
            i = (y * self.w + x) * 3
            self.px[i:i + 3] = bytes(c)

    def dot(self, x, y, r, c):
        x, y, r = int(round(x)), int(round(y)), int(round(r))
        for dy in range(-r, r + 1):
            for dx in range(-r, r + 1):
                if dx * dx + dy * dy <= r * r:
                    self._put(x + dx, y + dy, c)

    def line(self, x1, y1, x2, y2, w, c):
        n = int(max(abs(x2 - x1), abs(y2 - y1))) + 1
        r = max(0.5, w / 2.0)
        for i in range(n + 1):
            t = i / n
            self.dot(x1 + (x2 - x1) * t, y1 + (y2 - y1) * t, r, c)

    def rect(self, cx, cy, hw, hh, c):
        x0, x1 = int(round(cx - hw)), int(round(cx + hw))
        y0, y1 = int(round(cy - hh)), int(round(cy + hh))
        for y in range(max(0, y0), min(self.h, y1 + 1)):
            for x in range(max(0, x0), min(self.w, x1 + 1)):
                self._put(x, y, c)

    def rect_outline(self, cx, cy, hw, hh, c):
        for x in range(int(cx - hw), int(cx + hw) + 1):
            self._put(x, int(cy - hh), c)
            self._put(x, int(cy + hh), c)
        for y in range(int(cy - hh), int(cy + hh) + 1):
            self._put(int(cx - hw), y, c)
            self._put(int(cx + hw), y, c)

    def png(self, path):
        raw = bytearray()
        stride = self.w * 3
        for y in range(self.h):
            raw.append(0)
            raw += self.px[y * stride:(y + 1) * stride]
        comp = zlib.compress(bytes(raw), 6)

        def chunk(tag, data):
            c = struct.pack(">I", len(data)) + tag + data
            return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

        hdr = struct.pack(">IIBBBBB", self.w, self.h, 8, 2, 0, 0, 0)
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", hdr) + chunk(b"IDAT", comp) + chunk(b"IEND", b""))


def main():
    plan = json.load(open(os.path.join(HERE, "_pcb_place.json"), encoding="utf-8"))
    routes = json.load(open(os.path.join(HERE, "_pcb_routes.json"), encoding="utf-8"))
    bb = plan["board"]
    W = int((bb["x1"] - bb["x0"]) * SCALE) + 24
    H = int((bb["y1"] - bb["y0"]) * SCALE) + 24

    def tx(x): return (x - bb["x0"]) * SCALE + 12
    def ty(y): return (bb["y1"] - y) * SCALE + 12

    cv = Canvas(W, H)
    # 板框
    cv.rect_outline((W - 1) / 2, (H - 1) / 2, (W - 1) / 2 - 1, (H - 1) / 2 - 1, (120, 240, 170))

    # 焊盘
    for c in plan["columns"]:
        want = plan["pad_row_bot"] if c["row"] == "bot" else plan["pad_row_top"]
        for p in c["pads"]:
            if abs(p["y"] - want) > 1:
                cv.dot(tx(p["x"]), ty(p["y"]), MECH_R * SCALE, (70, 70, 90))
            else:
                cv.rect(tx(p["x"]), ty(p["y"]), PAD_W / 2 * SCALE, PAD_L / 2 * SCALE, (200, 165, 60))

    # 走线: 顶层红, 底层蓝
    for s in routes["segs"]:
        col = (255, 80, 80) if s["layer"] == 1 else (90, 170, 255)
        cv.line(tx(s["x1"]), ty(s["y1"]), tx(s["x2"]), ty(s["y2"]), max(1.0, s["w"] * SCALE), col)

    # 过孔
    for v in routes["vias"]:
        cv.dot(tx(v["x"]), ty(v["y"]), max(1.0, VIA_R * SCALE), (255, 255, 255))
        cv.dot(tx(v["x"]), ty(v["y"]), max(0.5, VIA_R * SCALE * 0.45), (10, 26, 18))

    out = os.path.join(HERE, "_pcb_preview.png")
    cv.png(out)
    st = routes["stats"]
    print("预览 -> %s  (%dx%d)" % (out, W, H))
    print("线段 %d, 过孔 %d, 其中 GND 过孔 %d" % (st["segs"], st["vias"], st["gnd_via"]))


if __name__ == "__main__":
    main()
