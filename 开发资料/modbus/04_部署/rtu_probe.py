#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
RS485 / Modbus RTU 物理层 + 链路层探针（真串口版）
=================================================
为什么不用 shell printf：
  · 该板 UART 不支持 TIOCSRS485（Errno 25），方向控制靠硬件/regulator；
  · shell 下 printf 会引入 DE 切换毛刺，0x55 这类周期图案会“假通过”；
  · 必须 8N1 + clocal + 无流控 + 精确时间戳，才能区分「回声」和「从站应答」。

用法：
  python3 rtu_probe.py                 # 115200，扫从站 1..10
  python3 rtu_probe.py --baud 9600
  python3 rtu_probe.py --addr 1 --verbose
"""
import argparse
import os
import select
import sys
import termios
import time

DEV = "/dev/ttyS1"


def crc16(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def build(unit, pdu):
    body = bytes([unit]) + pdu
    c = crc16(body)
    return body + bytes([c & 0xFF, (c >> 8) & 0xFF])


def open_port(dev, baud):
    """以 8N1 + clocal + 无流控 打开串口。tcgetattr 返回 7 元组：[iflag, oflag, cflag, lflag, ispeed, ospeed, cc]。"""
    fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    a = termios.tcgetattr(fd)

    a[2] &= ~(termios.PARENB | termios.CSTOPB | termios.CSIZE | termios.CRTSCTS)
    a[2] |= termios.CS8 | termios.CLOCAL | termios.CREAD

    a[0] &= ~(termios.IXON | termios.IXOFF | termios.IXANY | termios.INLCR |
              termios.ICRNL | termios.IGNCR | termios.ISTRIP |
              termios.BRKINT | termios.PARMRK | termios.IGNBRK)

    a[1] &= ~termios.OPOST

    a[3] &= ~(termios.ICANON | termios.ECHO | termios.ECHOE | termios.ECHOK |
              termios.ECHONL | termios.ISIG | termios.IEXTEN)

    speed = getattr(termios, "B%d" % baud)
    a[4] = speed
    a[5] = speed

    a[6][termios.VMIN] = 0
    a[6][termios.VTIME] = 0

    termios.tcsetattr(fd, termios.TCSANOW, a)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def xfer(fd, frame, wait=0.6, verbose=False):
    """发一帧，收一段时间。返回 (收到字节, 每字节时间戳)。"""
    termios.tcflush(fd, termios.TCIOFLUSH)
    t0 = time.time()
    os.write(fd, frame)
    buf = bytearray()
    stamps = []
    last = None
    while time.time() - t0 < wait:
        r, _, _ = select.select([fd], [], [], 0.005)
        if r:
            chunk = os.read(fd, 256)
            if chunk:
                now = time.time() - t0
                for b in chunk:
                    buf.append(b)
                    stamps.append(now)
                last = now
        elif buf and last is not None and (time.time() - t0 - last) > 0.010:
            break
    return bytes(buf), stamps


def hexs(b):
    return " ".join("%02X" % x for x in b)


def is_valid_resp(data, unit):
    if len(data) < 5:
        return False, "短帧"
    if data[0] != unit:
        return False, "地址不符(0x%02X)" % data[0]
    func = data[1]
    if func & 0x80:
        if len(data) >= 5 and crc16(data[:3]) == (data[3] | (data[4] << 8)):
            return True, "异常应答 code=0x%02X" % data[2]
        return False, "异常帧 CRC 错"
    if func in (0x03, 0x04):
        n = data[2]
        if len(data) >= 3 + n + 2 and crc16(data[:3 + n]) == (data[3 + n] | (data[4 + n] << 8)):
            return True, "读应答 数据=%s" % hexs(data[3:3 + n])
        return False, "读应答 CRC/长度错"
    if func in (0x05, 0x06):
        if len(data) >= 8 and crc16(data[:6]) == (data[6] | (data[7] << 8)):
            return True, "写回显 OK"
        return False, "写回显 CRC 错"
    return False, "未知功能码 0x%02X" % func


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dev", default=DEV)
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--addr", type=int, default=0, help="0=扫 1..10")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()

    print("=" * 62)
    print("RTU 探针  dev=%s  baud=%d" % (args.dev, args.baud))
    print("=" * 62)

    fd = open_port(args.dev, args.baud)
    try:
        # ---- 0) 回声保真度：发 3 个不同图案，看线路是否忠实 ----
        print("\n[0] 回声保真度测试（判断 TX 波形是否被破坏）")
        for pat, name in [(b"\x55" * 4, "55x4 周期"), (b"\x0F\xF0\x0F\xF0", "0FF0 对称"), (b"\x01\x03\x00\x3A", "0103 003A")]:
            rx, _ = xfer(fd, pat, wait=0.25)
            ok = "OK" if rx[:len(pat)] == pat else "MISMATCH"
            print("  发 %-16s 收 %-28s %s" % (hexs(pat), hexs(rx[:16]), ok))

        # ---- 1) 扫地址 + 读软件版本 0x003A ----
        addrs = [args.addr] if args.addr else list(range(1, 11))
        print("\n[1] 扫描从站 1..%d（功能码 0x03 读 0x003A 软件版本）" % (addrs[-1] if addrs else 0))
        found = []
        for a in addrs:
            fr = build(a, b"\x03\x00\x3A\x00\x01")
            rx, st = xfer(fd, fr, wait=0.30)
            # 去掉自身回声（若存在）
            body = rx
            if rx[:len(fr)] == fr:
                body = rx[len(fr):]
            ok, why = is_valid_resp(body, a)
            tag = "★★ 命中" if ok else "  "
            print("  %s addr=%-3d 发 %-24s 收 %-26s %s" % (tag, a, hexs(fr), hexs(rx[:20]), why))
            if ok:
                found.append((a, why))

        print("\n" + "=" * 62)
        if found:
            print("结果：找到 %d 个从站 -> %s" % (len(found), found))
        else:
            print("结果：**没有任何从站应答**")
            print("  可能原因（按概率）：")
            print("   1. 主板从站地址不是 1..10")
            print("   2. 主板波特率不是 %d" % args.baud)
            print("   3. RS485 方向控制没生效（DE 常使能，主板应答被自己顶掉）")
            print("   4. A/B 接反 或 缺 GND（共模漂移）")
        print("=" * 62)
    finally:
        os.close(fd)
    return 0 if found else 1


if __name__ == "__main__":
    sys.exit(main())
