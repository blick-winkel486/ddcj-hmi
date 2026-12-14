#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
真主板 RS485 总线行为探针 v2
============================
回答三个问题（v1 只回答了"多久回"）：
  A. 不发请求时，总线上有没有自发数据？（排除"主板/另一个主站在主动说话"）
  B. 一次请求，主板回几份？（排除"回两份导致主站第二次读到旧帧"）
  C. 连续快速请求，响应会不会重叠/粘连？

背景：裸测证明主板 4~24 ms 就回且 CRC 全对，但 Qt 里 1500 ms 收不到，
      日志显示"发送前丢弃残留 125 字节"——说明数据进过接收缓冲，却没被切成帧。
      要么总线上多出了别人发的数据，要么主板重复应答。

用法（先停服务）：
    systemctl stop ddcj-hmi
    python3 probe_bus.py
    systemctl start ddcj-hmi
"""

import os
import select
import sys
import termios
import time
import tty

DEV = "/dev/ttyS1"


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def build(fc, addr, qty, unit=1):
    f = bytes([unit, fc, (addr >> 8) & 0xFF, addr & 0xFF, (qty >> 8) & 0xFF, qty & 0xFF])
    c = crc16(f)
    return f + bytes([c & 0xFF, (c >> 8) & 0xFF])


def read_for(fd, seconds):
    """在 seconds 秒内收集所有字节，返回 (data, 到达时间点列表)"""
    buf = b""
    marks = []
    t0 = time.time()
    while time.time() - t0 < seconds:
        r, _, _ = select.select([fd], [], [], 0.02)
        if not r:
            continue
        try:
            d = os.read(fd, 4096)
        except OSError:
            break
        if d:
            buf += d
            marks.append((time.time() - t0, len(d)))
    return buf, marks


def main():
    try:
        fd = os.open(DEV, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError as e:
        print(f"[ERR] 打不开 {DEV}: {e}")
        return 1
    tty.setraw(fd)
    a = termios.tcgetattr(fd)
    a[4] = a[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, a)

    # ---------- A. 静默监听 ----------
    print("=" * 70)
    print("A. 静默监听 5 秒（不发任何请求）")
    buf, marks = read_for(fd, 5.0)
    if not buf:
        print("   结果：总线上无任何数据 —— 主板不会主动发，也没有别的设备在说话")
    else:
        print(f"   结果：收到 {len(buf)} 字节！到达时刻 {[(round(t*1000), n) for t, n in marks]}")
        print(f"   内容 {buf.hex(' ')[:200]}")

    # ---------- B. 一次请求回几份 ----------
    print("=" * 70)
    print("B. 发一次『读 0x0100 共 51 字』，收完后再监听 2 秒")
    req = build(3, 0x0100, 51)
    os.write(fd, req)
    buf, marks = read_for(fd, 2.0)
    total = sum(n for _, n in marks)
    print(f"   发送 {req.hex(' ')}")
    print(f"   2 秒内共收到 {total} 字节，分 {len(marks)} 段到达：")
    for t, n in marks:
        print(f"      +{t*1000:7.1f} ms  {n:3d} B")
    if total == 0:
        print("   >>> 没有任何应答！")
    elif total == 107:
        print("   >>> 只有一份 107 字节应答（51 字 ×2 + 5），正常，主板不重复发")
        print(f"   {buf.hex(' ')}")
    else:
        print(f"   >>> 字节数与单份应答(107)不符，可能是多份或粘连：{buf.hex(' ')[:300]}")

    # ---------- C. 连续请求 ----------
    print("=" * 70)
    print("C. 连发 3 次不同请求（间隔 50 ms，模拟主站快速轮询）")
    seq = [(0x0100, 51), (0x0000, 60), (0x0103, 1)]
    for addr, qty in seq:
        os.write(fd, build(3, addr, qty))
        time.sleep(0.05)
    buf, marks = read_for(fd, 2.0)
    print(f"   2 秒内共收到 {len(buf)} 字节，分 {len(marks)} 段到达")
    for t, n in marks:
        print(f"      +{t*1000:7.1f} ms  {n:3d} B")
    print(f"   合计应为 107+125+7=239 字节；实际 {len(buf)}", "✅ 符合" if len(buf) == 239 else "⚠ 不符")
    print(f"   内容 {buf.hex(' ')[:260]}")

    os.close(fd)
    print("=" * 70)
    return 0


if __name__ == "__main__":
    sys.exit(main())
