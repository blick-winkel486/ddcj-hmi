#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
真主板 RS485 往返时间探针（独立于 Qt 程序）
==========================================
目的：回答一个问题 —— **主板对一笔读请求，到底多久才回？**

为什么需要它：
    HMI 日志里反复出现「明明收到了完整的 125 字节应答帧，主站却判超时」，
    把超时从 500 ms 调到 1500 ms 也没用。这说明要么响应真的慢得离谱，
    要么请求/应答在时序上错位。在 Qt 程序里看不出来（拒帧只计数不打印），
    所以脱离程序、裸串口测一遍。

用法（必须先停 ddcj-hmi，否则串口被占）：
    systemctl stop ddcj-hmi
    python3 probe_real_rtt.py
    systemctl start ddcj-hmi

输出：每次请求的「首字节到达时间」和「整帧收完时间」。
"""

import os
import select
import sys
import termios
import time
import tty

DEV = "/dev/ttyS1"
BAUD = termios.B115200
UNIT = 1


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def build(fc: int, addr: int, qty: int) -> bytes:
    f = bytes([UNIT, fc, (addr >> 8) & 0xFF, addr & 0xFF, (qty >> 8) & 0xFF, qty & 0xFF])
    c = crc16(f)
    return f + bytes([c & 0xFF, (c >> 8) & 0xFF])   # RTU 的 CRC 低字节在前


def drain(fd, seconds=0.2):
    end = time.time() + seconds
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.02)
        if r:
            try:
                os.read(fd, 4096)
            except OSError:
                pass


def one(fd, addr, qty, timeout=5.0):
    req = build(0x03, addr, qty)
    drain(fd, 0.25)

    t0 = time.time()
    os.write(fd, req)
    buf = b""
    t_first = None
    while time.time() - t0 < timeout:
        r, _, _ = select.select([fd], [], [], 0.02)
        if not r:
            continue
        try:
            d = os.read(fd, 4096)
        except OSError:
            break
        if not d:
            continue
        if t_first is None:
            t_first = time.time() - t0
        buf += d
        # 0x03 应答：addr fc n data crc2
        if len(buf) >= 3 and buf[1] == 0x03:
            need = 3 + buf[2] + 2
            if len(buf) >= need:
                break
        if len(buf) >= 3 and (buf[1] & 0x80):
            if len(buf) >= 5:
                break
    total = time.time() - t0
    return req, buf, t_first, total


def main():
    try:
        fd = os.open(DEV, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError as e:
        print(f"[ERR] 打不开 {DEV}: {e}")
        return 1
    try:
        tty.setraw(fd)
        a = termios.tcgetattr(fd)
        a[4] = a[5] = BAUD
        termios.tcsetattr(fd, termios.TCSANOW, a)
    except termios.error as e:
        print(f"[ERR] 串口配置失败: {e}")
        os.close(fd)
        return 1

    cases = [
        ("信息区  0x0100 x51", 0x0100, 51),
        ("配置区  0x0000 x60", 0x0000, 60),
        ("状态区  0x0103 x1 ", 0x0103, 1),
        ("记录区  0x0200 x125", 0x0200, 125),
        ("信息区  0x0100 x51", 0x0100, 51),   # 重复一次，看是否稳定
    ]

    print(f"设备 {DEV} @115200 8N1  unit={UNIT}")
    print("-" * 78)
    for name, addr, qty in cases:
        req, buf, t_first, total = one(fd, addr, qty)
        if not buf:
            print(f"{name}  发送 {req.hex(' ')}")
            print(f"    >>> 5 秒内无任何响应")
            continue
        ok = ""
        if len(buf) >= 4:
            body = buf[:len(buf) - 2]
            want = crc16(body)
            got = buf[-2] | (buf[-1] << 8)
            ok = "CRC-OK" if want == got else f"CRC-BAD(算{want:04x} 收{got:04x})"
        first_s = f"{t_first*1000:7.1f} ms" if t_first is not None else "   —   "
        print(f"{name}  首字节 {first_s}  整帧 {total*1000:7.1f} ms  收 {len(buf):3d} B  {ok}")
        print(f"    发送 {req.hex(' ')}")
        print(f"    接收 {buf.hex(' ')[:150]}{' ...' if len(buf) > 50 else ''}")
        time.sleep(0.3)

    os.close(fd)
    print("-" * 78)
    print("判读：首字节 >500 ms 说明主板响应本身就慢；首字节很快但整帧慢 → 波特率/丢字节；")
    print("      偶尔有偶尔没有 → 时序或总线争用，不是单纯慢。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
