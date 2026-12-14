#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""摸清主板的单帧读上限到底是多少（各区域分别测）。

为什么要测：加固后日志立刻暴露有人一次读 60（配置区）和 125（记录区）。
但 51 这个上限只在 0x0000 上验过 —— 也许主板是"按区域"或"按字节"限制的。
不动手先测，免得把本来能用的记录区读法改坏。
"""
import os
import sys

sys.path.insert(0, "/root")
from rtu_probe2 import build, open_port, xfer, hexs  # noqa: E402


def probe(fd, reg, qty):
    fr = build(1, bytes([0x03, reg >> 8, reg & 0xFF, qty >> 8, qty & 0xFF]))
    rx = xfer(fd, fr, False, wait=0.8)
    if not rx:
        return None, "无应答"
    if rx[0] != 1:
        return None, "地址不符 0x%02X" % rx[0]
    if rx[1] & 0x80:
        return None, "异常应答 code=0x%02X" % rx[2]
    n = rx[2]
    got = n // 2
    want = 3 + n + 2
    crc_ok = len(rx) >= want
    return got, "%d 字节数据 = %d 字%s" % (n, got, "" if crc_ok else "（帧不完整）")


def main():
    fd = open_port("/dev/ttyS1", 115200)
    try:
        cases = [
            (0x0000, 60, "配置区 0x0000 x60"),
            (0x0000, 51, "配置区 0x0000 x51"),
            (0x0000, 52, "配置区 0x0000 x52"),
            (0x0100, 51, "信息区 0x0100 x51"),
            (0x0100, 60, "信息区 0x0100 x60"),
            (0x0200, 51, "记录区 0x0200 x51"),
            (0x0200, 125, "记录区 0x0200 x125"),
            (0x0200, 100, "记录区 0x0200 x100"),
            (0x0233, 36, "记录区 0x0233 x36"),
            (0x0D00, 125, "操作区 0x0D00 x125"),
        ]
        print("=" * 66)
        print("单帧读上限实测")
        print("=" * 66)
        for reg, qty, name in cases:
            got, why = probe(fd, reg, qty)
            flag = ""
            if got is not None and got != qty:
                flag = "  ← 截断了！要 %d 只给 %d" % (qty, got)
            print("  %-22s 请求 %3d  实得 %-4s  %s%s"
                  % (name, qty, ("%d" % got) if got is not None else "-", why, flag))
    finally:
        os.close(fd)
    return 0


if __name__ == "__main__":
    sys.exit(main())
