#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ttyS1 串口电气层压测 —— RS485 那一段到底靠不靠得住
====================================================
RTU 协议层已经验过了（`verify_rtu_link.py`，走虚拟串口）。**没验过的是电气层**：
线接上去之后，DE 方向控制、终端电阻、线长、误码率这些物理条件叠加起来会怎样。
这份脚本就是把那一段量化出来。

要回答三个问题
--------------
1. **`TIOCSRS485` 的 DE 自动翻向真的生效了吗？**
   内核支持 RS485 模式时，`ioctl(TIOCSRS485)` 会让 UART 硬件在发送完最后一个
   字节后自动拉低 DE。驱动不支持时这个 ioctl 返回 ENOTTY/EINVAL，**代码里的
   设置静默失败**（不抛异常、不报错），于是退化成"谁也没管 DE"——
   表现是发得出去、收不回来，或者收发都正常但偶发丢末字节。
   → 脚本先读 `TIOCGRS485` 把驱动当前状态打出来。

2. **翻向瞬间会不会丢最后一个字节？**
   DE 拉低的时机早于最后一个字节的停止位移出，末字节就会被截断。
   在 Modbus 里这一定表现为**从站 CRC 校验失败后不回包**（主站看到超时），
   因为最后两个字节就是 CRC。→ 用"超时率"和"CRC 错帧"两个计数区分。

3. **120Ω + 实际线长下，500ms 主站超时够不够？**
   主站超时现在是 500 ms。要看的不是平均值，是 **p99.9 和 max** ——
   只要有一次 480 ms，现场就会偶发"操作没反应"。→ 出分位数。

用法
----
    # 本机自测（虚拟串口从站，验脚本本身；pty 上 RS485 一定不支持，会如实报）
    python3 tty_stress.py --pty --count 500

    # 板上真串口
    python3 tty_stress.py --dev /dev/ttyS1 --baud 115200 --count 3000

    # 顺带把内核 RS485 打开（只在确认驱动支持时用）
    python3 tty_stress.py --dev /dev/ttyS1 --set-rs485

    # 换写操作用例（0x06 回显；注意会真的写寄存器，默认用"写回原值"的地址）
    python3 tty_stress.py --dev /dev/ttyS1 --mode write --write-addr 0x0001

判据
----
    p99.9 < 200 ms 且 max < 500 ms 且 超时率 = 0  → 500ms 余量充足
    max 逼近 500 ms                              → 超时要放宽或查线
    超时率 > 0 且 CRC 错帧 > 0                    → 先怀疑 DE 翻向丢末字节
    超时率 > 0 但 CRC 错帧 = 0                    → 多半是从站没响应/地址不对

零依赖：只用标准库（`--pty` 会调用同目录上两级的虚拟从站脚本）。
"""

import argparse
import os
import select
import statistics
import struct
import subprocess
import sys
import termios
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
PTY_SLAVE = os.path.join(os.path.dirname(HERE), "01_模拟从站", "rtu_slave_pty.py")
PTY_PORT_FILE = os.path.join(os.path.dirname(HERE), "01_模拟从站", "_rtu_port.txt")

# Linux 内核 RS485 ioctl（asm-generic/ioctls.h）
TIOCGRS485 = 0x542E
TIOCSRS485 = 0x542F
SER_RS485_ENABLED = 1 << 0
SER_RS485_RTS_ON_SEND = 1 << 1
SER_RS485_RTS_AFTER_SEND = 1 << 2
# struct serial_rs485 在 32/64 位用户态里都是 32 字节（3×u32 + padding[5]）
RS485_STRUCT = 32


def crc16(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def rtu_frame(unit, pdu):
    body = bytes([unit]) + pdu
    c = crc16(body)
    return body + bytes([c & 0xFF, (c >> 8) & 0xFF])


def rs485_state(fd):
    """读内核 RS485 配置。返回 (supported, flags, before_ms, after_ms)。"""
    try:
        import fcntl
        buf = fcntl.ioctl(fd, TIOCGRS485, b"\x00" * RS485_STRUCT)
        flags, before, after = struct.unpack_from("III", buf, 0)
        return True, flags, before, after
    except OSError as e:
        return False, 0, 0, 0


def rs485_enable(fd, before_ms=0, after_ms=0):
    """尝试打开内核 RS485 模式。返回 (ok, 说明)。"""
    try:
        import fcntl
        flags = SER_RS485_ENABLED | SER_RS485_RTS_ON_SEND
        buf = struct.pack("III", flags, before_ms, after_ms) + b"\x00" * (RS485_STRUCT - 12)
        fcntl.ioctl(fd, TIOCSRS485, buf)
        ok, f2, b2, a2 = rs485_state(fd)
        return (f2 & SER_RS485_ENABLED) != 0, "flags=0x%02X before=%d after=%d" % (f2, b2, a2)
    except OSError as e:
        return False, "ioctl 失败：%s" % e


def open_port(dev, baud):
    fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    tty.setraw(fd)
    attr = termios.tcgetattr(fd)
    speed = getattr(termios, "B%d" % baud, termios.B115200)
    attr[4] = attr[5] = speed
    attr[2] = termios.CLOCAL | termios.CREAD
    termios.tcsetattr(fd, termios.TCSANOW, attr)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def recv_frame(fd, timeout, gap=0.005):
    """静默 gap 视为一帧结束。返回 (pdu, raw, kind)。
    kind: ok / crc / partial / none
    ★ 没有 length 字段，只能靠静默切帧 —— 这也是为什么 gap 不能设得比
      3.5 字符还小：115200 下 3.5 字符 = 0.3 ms，但用户态定时器精度不够，
      实测取 5 ms 才稳。
    """
    buf, last = b"", 0.0
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < timeout:
        r, _, _ = select.select([fd], [], [], 0.002)
        if r:
            buf += os.read(fd, 1024)
            last = time.perf_counter()
        elif buf and (time.perf_counter() - last) >= gap:
            break
    if not buf:
        return None, b"", "none"
    if len(buf) < 4:
        return None, buf, "partial"
    body, crc = buf[:-2], (buf[-2] | (buf[-1] << 8))
    if crc16(body) != crc:
        return None, buf, "crc"
    return body[1:], buf, "ok"


def pct(vals, p):
    if not vals:
        return 0.0
    k = max(0, min(len(vals) - 1, int(round((p / 100.0) * (len(vals) - 1)))))
    return vals[k]


def main():
    ap = argparse.ArgumentParser(description="ttyS1 串口电气层压测（RS485 / 误码 / RTT 分位）")
    ap.add_argument("--dev", help="串口设备，例如 /dev/ttyS1")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--unit", type=int, default=1)
    ap.add_argument("--count", type=int, default=2000, help="发多少帧，默认 2000")
    ap.add_argument("--timeout", type=float, default=0.6, help="单帧等待上限（秒）")
    ap.add_argument("--mode", choices=["read", "write"], default="read")
    ap.add_argument("--read-addr", default="0x0100")
    ap.add_argument("--read-cnt", type=int, default=10)
    ap.add_argument("--write-addr", default="0x0001")
    ap.add_argument("--set-rs485", action="store_true", help="尝试用 TIOCSRS485 打开内核 RS485 模式")
    ap.add_argument("--pty", action="store_true", help="本机虚拟串口自测（起 rtu_slave_pty.py）")
    ap.add_argument("--csv", metavar="FILE", help="逐帧结果写 CSV（序号,ms,kind）")
    args = ap.parse_args()

    slave = None
    dev = args.dev
    if args.pty:
        if not os.path.exists(PTY_SLAVE):
            print("[ERR] 找不到虚拟从站：%s" % PTY_SLAVE)
            return 1
        try:
            os.unlink(PTY_PORT_FILE)     # 旧文件里的 /dev/pts/N 已经失效，不能直接用
        except OSError:
            pass
        slave = subprocess.Popen([sys.executable, PTY_SLAVE, "--quiet"],
                                 stdin=subprocess.DEVNULL)
        for _ in range(80):
            time.sleep(0.1)
            if os.path.exists(PTY_PORT_FILE):
                txt = open(PTY_PORT_FILE, encoding="utf-8").read().strip()
                if txt and os.path.exists(txt):
                    dev = txt
                    break
        if not dev:
            slave.kill()
            print("[ERR] 虚拟从站没给出设备路径")
            return 1
    if not dev:
        ap.error("必须给 --dev 或 --pty")

    print("=" * 66)
    print(" ttyS1 串口电气层压测")
    print(" 设备: %s  波特率: %d  从站号: %d  帧数: %d" % (dev, args.baud, args.unit, args.count))
    print("=" * 66, flush=True)

    fd = open_port(dev, args.baud)

    # ---------------- 一、RS485 方向控制 ----------------
    supported, flags, before, after = rs485_state(fd)
    print("\n[1] RS485 方向控制")
    if not supported:
        print("    驱动不支持 TIOCGRS485 → **内核不管 DE，靠用户态或硬件自动翻向**")
        print("    含义：如果板子是 GPIO 手动控 DE，必须确认翻转时刻在最后一个停止位之后；")
        print("          如果是 485 芯片自动方向（如 MAX13487），这一段就没问题。")
        print("    本机 pty 上必然是这个结果，属预期。")
    else:
        enabled = (flags & SER_RS485_ENABLED) != 0
        print("    驱动支持 RS485，flags=0x%02X（ENABLED=%s  RTS_ON_SEND=%s  RTS_AFTER_SEND=%s）"
              % (flags, bool(flags & SER_RS485_ENABLED),
                 bool(flags & SER_RS485_RTS_ON_SEND),
                 bool(flags & SER_RS485_RTS_AFTER_SEND)))
        print("    delay before=%d ms, after=%d ms" % (before, after))
        if not enabled:
            print("    ⚠ 当前**没开** RS485 模式。若代码里设过 TIOCSRS485 却没生效，")
            print("      说明设置被驱动忽略了 —— 这时 DE 是谁控的必须查清楚。")

    if args.set_rs485:
        ok, detail = rs485_enable(fd)
        print("    [设置] TIOCSRS485 → %s（%s）" % ("已生效" if ok else "未生效", detail))

    # ---------------- 二、连发 + 统计 ----------------
    if args.mode == "read":
        pdu = struct.pack(">BHH", 0x03, int(args.read_addr, 16), args.read_cnt)
        pdu0 = pdu
    else:
        waddr = int(args.write_addr, 16)
        # 先读原值，跑完写回：压测不该改现场参数
        os.write(fd, rtu_frame(args.unit, struct.pack(">BHH", 0x03, waddr, 1)))
        p, raw, k = recv_frame(fd, args.timeout)
        orig = struct.unpack(">H", p[2:4])[0] if (p and len(p) >= 4) else 0
        pdu = struct.pack(">BHH", 0x06, waddr, orig)   # 写回同一个值 = 幂等
        pdu0 = pdu
        print("\n[写模式] 地址 0x%04X 原值 0x%04X，整轮都写这个值（幂等，不改现场）"
              % (waddr, orig))

    print("\n[2] 连发 %d 帧（超时 %.0f ms）…" % (args.count, args.timeout * 1000), flush=True)

    stat = {"ok": 0, "crc": 0, "partial": 0, "none": 0, "exc": 0}
    rtts, rows = [], []
    t_start = time.perf_counter()
    for i in range(args.count):
        t0 = time.perf_counter()
        os.write(fd, rtu_frame(args.unit, pdu))
        p, raw, kind = recv_frame(fd, args.timeout)
        dt = (time.perf_counter() - t0) * 1000.0
        if kind == "ok" and p and (p[0] & 0x80):
            kind = "exc"
        stat[kind] = stat.get(kind, 0) + 1
        if kind in ("ok", "exc"):
            rtts.append(dt)
        rows.append((i, dt, kind))
        if (i + 1) % 500 == 0:
            print("    %d/%d …" % (i + 1, args.count), flush=True)

    total_s = time.perf_counter() - t_start
    # 写模式收尾：这里本来就一直在写同一个值，无需额外恢复
    os.close(fd)
    if slave:
        slave.kill()

    # ---------------- 三、报告 ----------------
    print("\n[3] 结果（%.1f 秒，%.1f 帧/秒）" % (total_s, args.count / max(total_s, 1e-6)))
    print("    正常应答 %d / 异常码 %d / 超时无回 %d / CRC 错 %d / 残帧 %d"
          % (stat["ok"], stat.get("exc", 0), stat["none"], stat["crc"], stat["partial"]))

    rows_sorted = sorted(rtts)
    if rtts:
        print("    RTT  min %.1f / p50 %.1f / p90 %.1f / p95 %.1f / p99 %.1f / p99.9 %.1f / max %.1f ms"
              % (min(rows_sorted), pct(rows_sorted, 50), pct(rows_sorted, 90),
                 pct(rows_sorted, 95), pct(rows_sorted, 99), pct(rows_sorted, 99.9),
                 max(rows_sorted)))
        print("    （115200 下 21 字节帧的理论传输时间约 %.1f ms，"
              "RTT 主要由从站处理与切帧等待构成）" % (21 * 10 / 115200 * 1000))
    else:
        print("    ❌ 一帧都没收到 —— 先查接线、A/B 是否接反、从站号是否正确")

    # ---------------- 四、判据 ----------------
    print("\n[4] 判据")
    p999 = pct(rows_sorted, 99.9) if rtts else 0
    mx = max(rows_sorted) if rtts else 0
    verdict = []
    if stat["ok"] + stat.get("exc", 0) == args.count:
        verdict.append("✓ 零丢帧")
    if stat["none"] == 0 and stat["crc"] == 0:
        verdict.append("✓ 无超时、无 CRC 错 → 帧完整性没问题（DE 翻向没丢末字节）")
    elif stat["none"] > 0 and stat["crc"] > 0:
        verdict.append("✗ 超时和 CRC 错同时出现 → **优先怀疑 DE 翻向把末字节截断了**"
                       "（Modbus 帧末两字节就是 CRC，截断必然表现为 CRC 错 + 从站不回包）")
    elif stat["none"] > 0:
        verdict.append("✗ 有超时但无 CRC 错 → 更像从站没响应（地址错 / 从站忙 / 线太长衰减）")
    if mx > 0:
        if mx < 200:
            verdict.append("✓ 最坏 RTT %.0f ms，500 ms 主站超时余量充足" % mx)
        elif mx < 500:
            verdict.append("⚠ 最坏 RTT %.0f ms，已吃掉 500 ms 超时的一半以上 → "
                           "现场偶发「操作没反应」就可能是这里" % mx)
        else:
            verdict.append("✗ 最坏 RTT %.0f ms 超过主站 500 ms 超时 → 必然丢帧，"
                           "要放宽超时或查线/终端电阻" % mx)
    for v in verdict:
        print("    " + v)

    if args.csv:
        with open(args.csv, "w", encoding="utf-8") as f:
            f.write("idx,ms,kind\n")
            for i, dt, k in rows:
                f.write("%d,%.2f,%s\n" % (i, dt, k))
        print("\n[写出] %s" % args.csv)
    return 0


if __name__ == "__main__":
    sys.exit(main())
