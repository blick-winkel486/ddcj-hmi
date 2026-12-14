#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
RS485 端口识别 + RTS 方向控制探针
=================================
背景：
  · 该板 UART 不支持 TIOCSRS485（Errno 25），内核接管不了 DE 翻向；
  · 若收发器 DE 接在 RTS 上，RTS 常高 = 永远在发送，从站应答会被自己顶掉；
  · 必须先搞清「哪个 /dev/ttySx 真的挂了 RS485 收发器」。

用法：
  python3 rtu_probe2.py --identify          # 逐个 tty 写非周期图案，看哪个有回声
  python3 rtu_probe2.py --dev /dev/ttyS1 --rts   # RTS 翻向 + 读从站 0x01
  python3 rtu_probe2.py --dev /dev/ttyS1         # 不掐 RTS 对照
"""
import argparse
import fcntl
import os
import select
import struct
import sys
import termios
import time

TIOCMGET = 0x5415
TIOCMBIS = 0x5416
TIOCMBIC = 0x5417
TIOCM_RTS = 0x004
TIOCM_DTR = 0x002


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
    s = getattr(termios, "B%d" % baud)
    a[4] = a[5] = s
    a[6][termios.VMIN] = 0
    a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def rts_state(fd):
    buf = struct.pack("I", 0)
    v = struct.unpack("I", fcntl.ioctl(fd, TIOCMGET, buf))[0]
    return bool(v & TIOCM_RTS)


def set_rts(fd, on):
    fcntl.ioctl(fd, TIOCMBIS if on else TIOCMBIC, struct.pack("I", TIOCM_RTS))


def read_for(fd, dur, gap=0.010):
    buf = bytearray()
    t0 = time.time()
    last = None
    while time.time() - t0 < dur:
        r, _, _ = select.select([fd], [], [], 0.004)
        if r:
            try:
                c = os.read(fd, 256)
            except BlockingIOError:
                # O_NONBLOCK 下 select 报可读但读空是可能的（尤其和别的进程抢同一个 tty）
                continue
            except OSError:
                break
            if c:
                buf += c
                last = time.time()
        elif buf and last and (time.time() - last) > gap:
            break
    return bytes(buf)


def hexs(b):
    return " ".join("%02X" % x for x in b)


def xfer(fd, frame, use_rts, wait=0.35):
    termios.tcflush(fd, termios.TCIOFLUSH)
    if use_rts:
        set_rts(fd, True)          # DE 使能 -> 发送
        time.sleep(0.001)
    os.write(fd, frame)
    termios.tcdrain(fd)            # 等最后一个 bit 真正发完
    if use_rts:
        time.sleep(0.001)          # 留一点保持时间
        set_rts(fd, False)         # 切回接收
    return read_for(fd, wait)


def identify():
    print("=" * 64)
    print("端口识别：对每个 ttySx 写 0F F0 0F F0（非周期图案），看谁有回声")
    print("  说明：0x55 是周期图案、错位也不变，会假通过，这里故意不用它")
    print("=" * 64)
    cands = []
    for n in ("/dev/ttyS1", "/dev/ttyS3", "/dev/ttyS1", "/dev/ttyS8"):
        if not os.path.exists(n):
            continue
        try:
            fd = open_port(n, 115200)
        except Exception as e:
            print("  %-12s 打不开: %s" % (n, e))
            continue
        try:
            pat = b"\x0F\xF0\x0F\xF0"
            rx = xfer(fd, pat, use_rts=False, wait=0.20)
            exact = rx[:4] == pat
            print("  %-12s 收 %-30s %s" % (n, hexs(rx[:12]), "★ 完全一致" if exact else ("有回声但走形" if rx else "无回声")))
            if rx:
                cands.append((n, exact))
        finally:
            os.close(fd)
    print("\n结论：有回声的端口 = %s" % ([c[0] for c in cands] or "无"))
    print("      RS485 收发器应该挂在这些口上；完全一致才说明没有位相错位")
    return 0


def run_modbus(dev, baud, use_rts):
    print("=" * 64)
    print("Modbus 探针  dev=%s baud=%d  RTS翻向=%s" % (dev, baud, "开" if use_rts else "关"))
    print("=" * 64)
    fd = open_port(dev, baud)
    try:
        print("  初始 RTS 电平 = %s" % ("高(TX)" if rts_state(fd) else "低(RX)"))

        print("\n[A] 回声保真度（非周期图案）")
        for pat, name in [(b"\x0F\xF0\x0F\xF0", "0FF0"), (b"\x01\x03\x00\x3A", "0103003A")]:
            rx = xfer(fd, pat, use_rts)
            print("   发 %-14s 收 %-30s %s" % (hexs(pat), hexs(rx[:14]),
                                              "OK" if rx[:len(pat)] == pat else "MISMATCH"))

        print("\n[B] 读从站 0x01 的 0x003A（软件版本），RTS 翻向=%s" % use_rts)
        fr = build(1, b"\x03\x00\x3A\x00\x01")
        rx = xfer(fd, fr, use_rts, wait=0.5)
        body = rx[len(fr):] if rx[:len(fr)] == fr else rx
        print("   发 %s" % hexs(fr))
        print("   收 %s" % (hexs(rx) or "(空)"))
        if body and len(body) >= 5 and body[0] == 1:
            print("   >>> 从站有应答！%s" % hexs(body))
        elif body:
            print("   去回声后: %s（不是 0x01 的合法应答）" % hexs(body))
        else:
            print("   >>> 无应答")

        print("\n[C] 扫地址 1..8（RTS 翻向=%s）" % use_rts)
        for a in range(1, 9):
            f2 = build(a, b"\x03\x00\x3A\x00\x01")
            rx2 = xfer(fd, f2, use_rts, wait=0.28)
            b2 = rx2[len(f2):] if rx2[:len(f2)] == f2 else rx2
            hit = b2 and len(b2) >= 5 and b2[0] == a
            print("   addr=%-2d 收 %-32s %s" % (a, hexs(rx2[:16]), "★★ 命中" if hit else ""))
    finally:
        os.close(fd)
    return 0


def timing(dev):
    """用 tcdrain 实测硬件真实波特率。
    发 1000 字节（约 87ms @115200），跑 3 次取最小值，排除调度抖动。
    这是唯一能证明「波特率到底改没改」的办法 —— termios 读回来只是软件状态。"""
    N = 1000
    print("=" * 68)
    print("波特率实测（发 %d 字节 0x00，tcdrain 计时，3 次取最小）" % N)
    print("=" * 68)
    for b in (115200, 57600, 38400, 19200, 9600):
        fd = open_port(dev, b)
        try:
            best = 1e9
            for _ in range(3):
                termios.tcflush(fd, termios.TCOFLUSH)
                t0 = time.time()
                os.write(fd, b"\x00" * N)
                termios.tcdrain(fd)
                best = min(best, time.time() - t0)
            exp = N * 10.0 / b
            actual = N * 10.0 / best
            flag = "OK" if abs(best - exp) < exp * 0.15 else "★ 实测与设定不符"
            print("  设 %-6d 实测 %7.2f ms  理论 %7.2f ms  =>  实际约 %7.0f baud   %s"
                  % (b, best * 1000, exp * 1000, actual, flag))
        finally:
            os.close(fd)
    return 0


def read_map(dev, baud):
    """按点表读一批关键寄存器，肉眼核对映射是否正确。"""
    PT = [
        (0x0000, 1, "MODULE_ADDR 模块地址"),
        (0x0001, 1, "BAUD_RATE   对外波特率"),
        (0x0002, 1, "WIRELESS_ALM 无线测温告警 /10C"),
        (0x0013, 1, "SMOKE_ALM   烟感告警 ppm"),
        (0x0019, 1, "SENSOR2_TYPE 接口2类型"),
        (0x003A, 1, "SOFT_VER    软件版本(11=V1.1)"),
        (0x0100, 1, "SW1_STATE   开入+带电位"),
        (0x0101, 1, "ALARM1      告警字"),
        (0x0102, 1, "ALARM2"),
        (0x0032, 2, "测温数据区(试读2字)"),
    ]
    print("=" * 70)
    print("按点表读关键寄存器  dev=%s baud=%d" % (dev, baud))
    print("=" * 70)
    fd = open_port(dev, baud)
    ok = 0
    try:
        for reg, cnt, note in PT:
            fr = build(1, bytes([0x03, reg >> 8, reg & 0xFF, 0x00, cnt]))
            rx = xfer(fd, fr, False, wait=0.35)
            if len(rx) >= 3 + 2 * cnt + 2 and rx[0] == 1 and rx[1] == 0x03:
                n = rx[2]
                data = rx[3:3 + n]
                # ★ Modbus 寄存器是**大端**（高字节在前），这里别再写成小端
                vals = [(data[i] << 8) | data[i + 1] for i in range(0, n - 1, 2)]
                print("  0x%04X  %-28s = %s   (raw %s)" % (reg, note, vals, hexs(data)))
                ok += 1
            elif rx and rx[1] & 0x80:
                print("  0x%04X  %-28s 异常应答 code=0x%02X" % (reg, note, rx[2]))
            else:
                print("  0x%04X  %-28s 无应答/异常: %s" % (reg, note, hexs(rx) or "(空)"))
    finally:
        os.close(fd)
    print("\n  成功 %d / %d" % (ok, len(PT)))
    return 0


def dump_all(dev, baud):
    """连读 0x0100~0x0132（51 字）+ 0x0000~0x003B（60 字），给界面比对用。"""
    print("=" * 70)
    print("寄存器快照  dev=%s baud=%d" % (dev, baud))
    print("=" * 70)
    fd = open_port(dev, baud)
    try:
        for base, cnt, tag in ((0x0000, 60, "配置区"), (0x0100, 51, "设备信息区")):
            regs = {}
            off = 0
            while off < cnt:
                n = min(125, cnt - off)
                fr = build(1, bytes([0x03, (base + off) >> 8, (base + off) & 0xFF, 0x00, n]))
                rx = xfer(fd, fr, False, wait=0.6)
                if len(rx) >= 3 + 2 * n + 2 and rx[0] == 1 and rx[1] == 0x03:
                    for k in range(n):
                        regs[base + off + k] = (rx[3 + 2 * k] << 8) | rx[4 + 2 * k]
                else:
                    print("  0x%04X x%d 读取失败: %s" % (base + off, n, hexs(rx[:12])))
                off += n
            print("\n--- %s 0x%04X~0x%04X ---" % (tag, base, base + cnt - 1))
            row = []
            for k in range(base, base + cnt):
                if k in regs:
                    row.append("0x%04X=%5d(0x%04X)" % (k, regs[k], regs[k]))
                if len(row) == 3:
                    print("  " + "  ".join(row))
                    row = []
            if row:
                print("  " + "  ".join(row))
            if tag == "设备信息区" and 0x0100 in regs:
                s = regs[0x0100]
                print("\n  ★ 0x0100 SW1_STATE = 0x%04X 逐位：" % s)
                names = ["inClose合位", "inOpen分位", "inTest试验位", "inWork工作位",
                         "inEarth接地刀", "inStore储能", "inSpare备用", "live高压带电"]
                for i, nm in enumerate(names):
                    print("     bit%d %-12s = %d" % (i, nm, (s >> i) & 1))
    finally:
        os.close(fd)
    return 0


def coil_test(dev, baud):
    """写每个控制线圈 → 立刻回读 0x0103/0x0104/0x0100 → 再解除。
    目的：验证「界面按钮 ↔ 主板实际状态」是否闭环，哪些是空壳。"""
    plan = [
        (11, "COIL_SELFCHECK 带电检测自检"),
        (13, "COIL_NOCLOSE   禁止合闸"),
        (14, "COIL_LISTING   挂牌"),
        (7,  "COIL_RESET     装置复归"),
    ]
    print("=" * 74)
    print("控制线圈闭环测试  dev=%s baud=%d" % (dev, baud))
    print("=" * 74)
    fd = open_port(dev, baud)

    def rd(reg, n=1):
        fr = build(1, bytes([0x03, reg >> 8, reg & 0xFF, 0x00, n]))
        rx = xfer(fd, fr, False, wait=0.35)
        if len(rx) >= 5 + 2 * n and rx[0] == 1 and rx[1] == 0x03:
            return [(rx[3 + 2 * k] << 8) | rx[4 + 2 * k] for k in range(n)]
        return None

    def wr_coil(c, on):
        v = 0xFF00 if on else 0x0000
        fr = build(1, bytes([0x05, c >> 8, c & 0xFF, v >> 8, v & 0xFF]))
        return xfer(fd, fr, False, wait=0.35)

    try:
        print("  基线: 0x0100=%s 0x0103=%s 0x0104=%s\n"
              % (rd(0x0100), rd(0x0103), rd(0x0104)))
        for c, name in plan:
            r_on = wr_coil(c, True)
            echo_on = len(r_on) >= 8 and r_on[1] == 0x05
            s_on = (rd(0x0100), rd(0x0103), rd(0x0104))
            r_off = wr_coil(c, False)
            s_off = (rd(0x0100), rd(0x0103), rd(0x0104))
            print("  线圈 %-2d %-26s 写1回显=%s  置位后 0100=%s 0103=%s 0104=%s"
                  % (c, name, "OK" if echo_on else ("异常 " + hexs(r_on[:6])), *s_on))
            print("                                        解除后 0100=%s 0103=%s 0104=%s"
                  % s_off)
            changed = s_on != s_off
            print("         → %s\n" % ("状态可区分（有回读变化）" if changed
                                       else "★ 回读无变化：主板不体现该操作，界面只能靠本地掩码"))
    finally:
        os.close(fd)
    return 0


def set_time(dev, baud, dry=False):
    """按点表写 0x000D~0x0012（年/月/日/时/分/秒）给主板对时，并回读校验。
    实测要点：主板 RTC 是 2 位年（读回 23 = 2023），写 26 = 2026。"""
    import datetime
    now = datetime.datetime.now()
    vals = [now.year % 100, now.month, now.day, now.hour, now.minute, now.second]
    names = ["年(2位)", "月", "日", "时", "分", "秒"]
    print("=" * 70)
    print("主板对时  dev=%s baud=%d%s" % (dev, baud, "  [DRY-RUN]" if dry else ""))
    print("  写入: %s  ->  %s" % (now.strftime("%Y-%m-%d %H:%M:%S"), vals))
    print("=" * 70)
    fd = open_port(dev, baud)

    def rd(reg, n):
        fr = build(1, bytes([0x03, reg >> 8, reg & 0xFF, 0x00, n]))
        rx = xfer(fd, fr, False, wait=0.4)
        if len(rx) >= 5 + 2 * n and rx[0] == 1:
            return [(rx[3 + 2 * k] << 8) | rx[4 + 2 * k] for k in range(n)]
        return None

    try:
        before = rd(0x000D, 6)
        print("  对时前读回: %s" % before)
        if dry:
            print("  (dry-run 不写)")
            return 0
        for i, v in enumerate(vals):
            fr = build(1, bytes([0x06, 0x00, 0x0D + i, 0x00, v]))
            rx = xfer(fd, fr, False, wait=0.35)
            ok = len(rx) >= 8 and rx[1] == 0x06
            print("  %-8s 写 %3d  回显=%s" % (names[i], v, "OK" if ok else hexs(rx[:8])))
        after = rd(0x000D, 6)
        print("  对时后读回: %s" % after)
        if after == vals:
            print("  >>> 对时成功，回读完全一致")
        elif after:
            diff = [(names[i], vals[i], after[i]) for i in range(6) if after[i] != vals[i]]
            print("  >>> 回读不一致：%s" % diff)
        else:
            print("  >>> 回读失败（无应答）")
    finally:
        os.close(fd)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--identify", action="store_true")
    ap.add_argument("--timing", action="store_true")
    ap.add_argument("--map", action="store_true")
    ap.add_argument("--dump", action="store_true")
    ap.add_argument("--coils", action="store_true")
    ap.add_argument("--settime", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--dev", default="/dev/ttyS1")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--rts", action="store_true", help="用 RTS 控制收发方向")
    a = ap.parse_args()
    if a.identify:
        return identify()
    if a.timing:
        return timing(a.dev)
    if a.map:
        return read_map(a.dev, a.baud)
    if a.dump:
        return dump_all(a.dev, a.baud)
    if a.coils:
        return coil_test(a.dev, a.baud)
    if a.settime:
        return set_time(a.dev, a.baud, a.dry_run)
    return run_modbus(a.dev, a.baud, a.rts)


if __name__ == "__main__":
    sys.exit(main())
