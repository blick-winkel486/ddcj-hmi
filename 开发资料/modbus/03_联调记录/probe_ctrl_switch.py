#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
控制界面开关（0x0037）探针
==========================
一次图那 5 个控制按钮全部 `enabled: controlEnabled`，而这个值来自主板 0x0037 的 bit0
（点表口径：.0 = 进入控制界面，.1 = 退出控制界面）。读出来是 0 就全灰。

本脚本验证三件事：
  1. 现在 0x0037 读出来是多少
  2. 写 0x0001（进入控制界面）主板**有没有回 ACK**
  3. 写完再读，值有没有真的变

为什么必须单独验：这台主板已知"写线圈/寄存器不回执"，
如果 0x0037 也写不进去，界面上那个开关就是死开关，一次图永远解锁不了。

用法（必须先停服务，串口独占）：
    systemctl stop ddcj-hmi
    python3 probe_ctrl_switch.py
    systemctl start ddcj-hmi
"""

import os
import select
import sys
import termios
import time
import tty

DEV = "/dev/ttyS1"
UNIT = 1
REG = 0x0037


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def frame(pdu: bytes) -> bytes:
    f = bytes([UNIT]) + pdu
    c = crc16(f)
    return f + bytes([c & 0xFF, (c >> 8) & 0xFF])


def build_read(addr, qty=1):
    return frame(bytes([0x03, (addr >> 8) & 0xFF, addr & 0xFF, (qty >> 8) & 0xFF, qty & 0xFF]))


def build_write(addr, val):
    return frame(bytes([0x06, (addr >> 8) & 0xFF, addr & 0xFF, (val >> 8) & 0xFF, val & 0xFF]))


def drain(fd, sec=0.25):
    end = time.time() + sec
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.02)
        if r:
            try:
                os.read(fd, 4096)
            except OSError:
                pass


def xact(fd, frm, timeout=2.0):
    """发一帧，收一帧，返回 (原始字节, 耗时ms)"""
    drain(fd)
    t0 = time.time()
    os.write(fd, frm)
    buf = b""
    while time.time() - t0 < timeout:
        r, _, _ = select.select([fd], [], [], 0.02)
        if not r:
            continue
        try:
            d = os.read(fd, 4096)
        except OSError:
            break
        if d:
            buf += d
            # 0x03 应答：addr fc n data crc2；0x06 应答原样回显 8 字节
            if len(buf) >= 3:
                if buf[1] == 0x03 and len(buf) >= 3 + buf[2] + 2:
                    break
                if buf[1] == 0x06 and len(buf) >= 8:
                    break
                if buf[1] & 0x80 and len(buf) >= 5:
                    break
    return buf, (time.time() - t0) * 1000


def parse_read(buf):
    if len(buf) < 5 or buf[1] != 0x03:
        return None
    n = buf[2]
    data = buf[3:3 + n]
    return [(data[i] << 8) | data[i + 1] for i in range(0, n - 1, 2)]


def main():
    try:
        fd = os.open(DEV, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError as e:
        print(f"[ERR] 打不开 {DEV}: {e}（先 systemctl stop ddcj-hmi）")
        return 1
    tty.setraw(fd)
    a = termios.tcgetattr(fd)
    a[4] = a[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, a)

    print("=" * 66)
    print(f"1) 读 0x{REG:04X}（控制界面开关）")
    buf, ms = xact(fd, build_read(REG))
    if not buf:
        print("   >>> 无响应")
        os.close(fd)
        return 1
    vals = parse_read(buf)
    print(f"   原始 {buf.hex(' ')}   {ms:.1f} ms")
    if vals is None:
        print("   >>> 不是正常读应答")
        os.close(fd)
        return 1
    v = vals[0]
    print(f"   值 = 0x{v:04X}   bit0(进入控制界面) = {v & 1}   bit1(退出) = {(v >> 1) & 1}")
    print(f"   ⇒ 界面上 controlEnabled = {bool(v & 1)}"
          f"（{'控制按钮可用' if v & 1 else '控制按钮全部禁用'}）")

    print("=" * 66)
    print(f"2) 写 0x{REG:04X} = 0x0001（进入控制界面），看有没有 ACK")
    buf, ms = xact(fd, build_write(REG, 0x0001))
    if not buf:
        print(f"   >>> 2 秒内没有任何回包 —— 主板不接受这笔写（与已知的"
              f"『写线圈/寄存器不回执』一致）")
    else:
        print(f"   回包 {buf.hex(' ')}   {ms:.1f} ms"
              + ("   ✅ 原样回显 = ACK" if len(buf) >= 8 and buf[1] == 0x06 else ""))

    print("=" * 66)
    print(f"3) 再读 0x{REG:04X}，看值有没有真的变")
    time.sleep(0.3)
    buf, ms = xact(fd, build_read(REG))
    vals2 = parse_read(buf) if buf else None
    if vals2 is None:
        print("   >>> 读不到")
    else:
        v2 = vals2[0]
        print(f"   值 = 0x{v2:04X}（写前 0x{v:04X}）  {ms:.1f} ms")
        if v2 != v:
            print("   ✅ 值变了 —— 开关是有效的")
        else:
            print("   ⚠ 值没变 —— 写没落地（或主板需要其它前置条件）")

    os.close(fd)
    print("=" * 66)
    return 0


if __name__ == "__main__":
    sys.exit(main())
