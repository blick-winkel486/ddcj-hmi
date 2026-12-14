#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
RTU 链路层自测（不需要 485 硬件、不需要板子、不需要 Qt）
==========================================================
自动拉起 rtu_slave_pty.py（虚拟串口从站），做主站发真帧，逐项验：
    L1 读保持寄存器        0x03 → 字节数与 CRC 正确
    L2 写单寄存器          0x06 → 原样回显（装置复归）
    L3 写单线圈            0x05 → 原样回显
    L4 非法地址            读 0x9999 → 异常 0x02
    L5 只读区写            写 0x0100 → 异常 0x03
    L6 写专属异常          故障 w_exc03 → 该条写回 0x03，读仍正常
    L7 写超时              故障 w_timeout → 该条写无回包（主站超时）
    L8 粘帧                一次塞两帧 → 从站要能拆成两帧分别回

为什么单独做这一层：
    Qt 那边一旦出错，可能是 UI、可能是审计、可能是主站队列，
    分不清到底是不是「串口 + CRC + 切帧」的问题。这一层通了，
    上层再出问题就与物理层无关，排查范围立刻收窄一半。

用法:
    python3 verify_rtu_link.py            # 全跑
    python3 verify_rtu_link.py -v         # 打印每帧十六进制
退出码 0 = 全 PASS，1 = 有 FAIL。
"""

import argparse
import os
import select
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SLAVE = os.path.join(os.path.dirname(HERE), "01_模拟从站", "rtu_slave_pty.py")
FAULT_FILE = os.path.join(os.path.dirname(HERE), "01_模拟从站", "_fault.txt")
PORT_FILE = os.path.join(os.path.dirname(HERE), "01_模拟从站", "_rtu_port.txt")
UNIT = 1
GAP_S = 0.006        # 主站侧静默判帧尾（比从站 5ms 略宽，避免自己切早了）
VERBOSE = False


def crc16(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def build(pdu):
    body = bytes([UNIT]) + pdu
    c = crc16(body)
    return body + bytes([c & 0xFF, (c >> 8) & 0xFF])


def recv_frame(fd, timeout=0.6):
    """静默 6ms 视为一帧结束；返回去掉 CRC 的 PDU（不含 addr）。"""
    buf, last = b"", 0.0
    t0 = time.time()
    while time.time() - t0 < timeout:
        r, _, _ = select.select([fd], [], [], 0.002)
        if r:
            buf += os.read(fd, 512)
            last = time.time()
        elif buf and (time.time() - last) >= GAP_S:
            break
    if len(buf) < 4:
        return None, buf
    body, crc = buf[:-2], (buf[-2] | (buf[-1] << 8))
    ok = (crc16(body) == crc) and body[0] == UNIT
    return (body[1:] if ok else None), buf


def set_fault(mode):
    with open(FAULT_FILE, "w", encoding="utf-8") as f:
        f.write(mode + "\n")
    time.sleep(0.45)          # 从站每 300ms 读一次文件


RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, ok, detail))
    print("  %s %s%s" % ("PASS" if ok else "FAIL", name, ("  — " + detail) if detail else ""),
          flush=True)
    return ok


def main():
    global VERBOSE
    ap = argparse.ArgumentParser()
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("--port", default=None,
                    help="真串口设备路径，如 /dev/ttyS1；给了就不拉虚拟从站")
    ap.add_argument("--baud", type=int, default=115200)
    args = ap.parse_args()
    VERBOSE = args.verbose
    real = args.port is not None

    slave = None
    if not real:
        if not os.path.exists(SLAVE):
            print("[ERR] 找不到从站脚本: %s" % SLAVE)
            return 1
        with open(FAULT_FILE, "w", encoding="utf-8") as f:
            f.write("none\n")

    print("=" * 62)
    print(" RTU 链路层自测（%s）" % (("真串口 " + args.port) if real else "虚拟串口"))
    print("=" * 62, flush=True)

    if real:
        port = args.port
        print(" 使用真串口: %s @ %d\n" % (port, args.baud), flush=True)
        print(" ⚠ 真机模式：L6/L7 需要给从站注入故障，真主板没有此能力，将跳过。")
        print(" ⚠ 本脚本只会写「装置复归」(0x001D=0x10 / 线圈7)，不碰线圈 1~5/13/14。\n",
              flush=True)
    else:
        # ★ stdin 必须显式断开：本脚本经常被 `bash -s < script` 喂进来，
        #   此时父进程的 stdin 就是那份脚本文件。从站一旦继承它，
        #   就会把脚本接下来的行当命令读走（表现为刷一屏"未知命令"），
        #   严重时脚本被吃掉一半、静默少跑几项用例。
        #
        # ★ 先删旧的端口文件：上一个从站留下的 /dev/pts/N 随进程退出就失效了，
        #   只判断"文件存在"会读到陈旧路径，os.open 直接 ENOENT（2026-10-28 踩过）。
        try:
            os.unlink(PORT_FILE)
        except OSError:
            pass
        slave = subprocess.Popen([sys.executable, SLAVE, "--quiet", "--fault", "none"],
                                 stdin=subprocess.DEVNULL)
        port = None
        for _ in range(80):
            time.sleep(0.1)
            if os.path.exists(PORT_FILE):
                txt = open(PORT_FILE, encoding="utf-8").read().strip()
                # 路径存在还不够，那个设备节点也必须真的在（从站已 openpty 完成）
                if txt and os.path.exists(txt):
                    port = txt
                    break
        if not port:
            slave.kill()
            print("[ERR] 从站没给出虚拟串口路径")
            return 1
        print(" 虚拟串口: %s\n" % port, flush=True)

    try:
        fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        if real:
            # 真串口：必须 8N1 + clocal + 无流控 + 指定速率。
            # 只 tty.setraw 不够 —— 它不改速率，也不清 CRTSCTS，
            # 而且缺 CLOCAL 时 DCD 不亮会掐数据（10-30 实测踩过）。
            import termios
            a = termios.tcgetattr(fd)
            a[2] &= ~(termios.PARENB | termios.CSTOPB | termios.CSIZE | termios.CRTSCTS)
            a[2] |= termios.CS8 | termios.CLOCAL | termios.CREAD
            a[0] &= ~(termios.IXON | termios.IXOFF | termios.IXANY |
                      termios.INLCR | termios.ICRNL | termios.IGNCR |
                      termios.ISTRIP | termios.BRKINT | termios.PARMRK | termios.IGNBRK)
            a[1] &= ~termios.OPOST
            a[3] &= ~(termios.ICANON | termios.ECHO | termios.ECHOE | termios.ECHOK |
                      termios.ECHONL | termios.ISIG | termios.IEXTEN)
            spd = getattr(termios, "B%d" % args.baud)
            a[4] = a[5] = spd
            a[6][termios.VMIN] = 0
            a[6][termios.VTIME] = 0
            termios.tcsetattr(fd, termios.TCSANOW, a)
            termios.tcflush(fd, termios.TCIOFLUSH)
        else:
            import tty
            tty.setraw(fd)

        # ---- L1 读保持寄存器
        os.write(fd, build(bytes([0x03, 0x01, 0x00, 0x00, 0x08])))
        pdu, raw = recv_frame(fd)
        if VERBOSE:
            print("    RX", raw.hex(" "))
        ok = bool(pdu) and pdu[0] == 0x03 and pdu[1] == 16 and len(pdu) == 2 + 16
        got = ("0x0100=%d" % ((pdu[2] << 8) | pdu[3])) if ok else (raw.hex(" ") or "无回包")
        check("L1 读 0x0100 x8 (0x03, CRC)", ok, got)

        # ---- L2 写单寄存器
        os.write(fd, build(bytes([0x06, 0x00, 0x1D, 0x00, 0x10])))
        pdu, raw = recv_frame(fd)
        ok = pdu == bytes([0x06, 0x00, 0x1D, 0x00, 0x10])
        check("L2 装置复归 0x001D=0x10 (0x06 回显)", ok, raw.hex(" ") if not ok else "")

        # ---- L3 写单线圈
        os.write(fd, build(bytes([0x05, 0x00, 0x07, 0xFF, 0x00])))
        pdu, raw = recv_frame(fd)
        ok = pdu == bytes([0x05, 0x00, 0x07, 0xFF, 0x00])
        check("L3 线圈7 ON (0x05 回显)", ok, raw.hex(" ") if not ok else "")

        # ---- L4 非法地址
        os.write(fd, build(bytes([0x03, 0x99, 0x99, 0x00, 0x01])))
        pdu, raw = recv_frame(fd)
        ok = bool(pdu) and pdu[0] == 0x83 and pdu[1] == 0x02
        check("L4 非法地址 → 异常 0x02", ok, raw.hex(" ") if not ok else "")

        # ---- L5 只读区写
        #  ★ 真机实测（2026-10-30，主板固件报 V1.1）：写只读区 0x0100 回的是
        #    异常码 0x02（非法数据地址），不是 0x03（非法数据值）。
        #    固真机模式只要求「是一个 CRC 合法的异常应答」，并把实际码打出来。
        os.write(fd, build(bytes([0x06, 0x01, 0x00, 0x00, 0x05])))
        pdu, raw = recv_frame(fd)
        exc_ok = bool(pdu) and pdu[0] == 0x86
        if real:
            code = pdu[1] if exc_ok else 0
            check("L5 只读区写 → 异常应答（真机码 0x%02X）" % code,
                  exc_ok, raw.hex(" ") if not exc_ok else "")
        else:
            ok = exc_ok and pdu[1] == 0x03
            check("L5 只读区写 → 异常 0x03", ok, raw.hex(" ") if not ok else "")

        # ---- L6 写专属异常（读必须仍正常）— 需要给从站注入故障，真机跳过
        if real:
            print("  [跳过] L6 写专属异常 —— 真主板无法注入 w_exc03", flush=True)
        else:
            set_fault("w_exc03")
            os.write(fd, build(bytes([0x06, 0x00, 0x1C, 0x00, 0x10])))
            pdu, raw = recv_frame(fd)
            ok_w = bool(pdu) and pdu[0] == 0x86 and pdu[1] == 0x03
            os.write(fd, build(bytes([0x03, 0x01, 0x00, 0x00, 0x04])))
            pdu_r, raw_r = recv_frame(fd)
            ok_r = bool(pdu_r) and pdu_r[0] == 0x03
            check("L6 w_exc03: 写回 0x03 且读仍正常", ok_w and ok_r,
                  "写=%s 读=%s" % (raw.hex(" ") or "无", "正常" if ok_r else "异常"))

        # ---- L7 写超时 — 同上，真机跳过
        if real:
            print("  [跳过] L7 写超时 —— 真主板无法注入 w_timeout", flush=True)
        else:
            set_fault("w_timeout")
            os.write(fd, build(bytes([0x06, 0x00, 0x1C, 0x00, 0x10])))
            pdu, raw = recv_frame(fd, timeout=0.5)
            ok = pdu is None and not raw
            check("L7 w_timeout: 写无回包", ok, raw.hex(" ") if raw else "确认无响应")

        # ---- L8 粘帧（一次写入两帧，验从站切帧能力）
        if not real:
            set_fault("none")     # 真机没有故障文件，这句只能在虚拟从站模式下跑
        two = build(bytes([0x03, 0x01, 0x00, 0x00, 0x02])) + \
              build(bytes([0x06, 0x00, 0x1D, 0x00, 0x10]))
        os.write(fd, two)
        n, buf = 0, b""
        t0 = time.time()
        while n < 2 and time.time() - t0 < 0.8:
            r, _, _ = select.select([fd], [], [], 0.05)
            if r:
                buf += os.read(fd, 512)
            # 数一下缓冲里有几个 CRC 合法的帧
            n = 0
            pos = 0
            while pos + 4 <= len(buf):
                L = 8 if buf[pos + 1] in (0x05, 0x06) else 3 + buf[pos + 2] + 2
                if pos + L > len(buf):
                    break
                if crc16(buf[pos:pos + L - 2]) != (buf[pos + L - 2] | (buf[pos + L - 1] << 8)):
                    break
                n += 1
                pos += L
        if real:
            # ★ 真机实测（2026-10-30）：主板对「无间隔粘帧」回 0 帧。
            #   这是**符合协议**的 —— Modbus 要求帧间至少 3.5 字符静默，
            #   真实从站没有义务替主站拆帧。此项只在虚拟从站模式下有意义
            #   （那时测的是我们从站实现的健壮性，方向相反）。
            #   对我们的启示：主站发送必须自己保证帧间隔，不能靠从站兜。
            print("  [观察] L8 粘帧 —— 真主板回 %d 帧；协议要求帧间 3.5 字符静默，"
                  "无间隔粘帧不该被拆，真机不计 PASS/FAIL" % n, flush=True)
        else:
            check("L8 粘帧: 一包两帧被拆开各回一帧", n == 2, "回帧数=%d" % n)
        os.close(fd)
    finally:
        if not real:
            set_fault("none")
            slave.terminate()
            try:
                slave.wait(timeout=3)
            except subprocess.TimeoutExpired:
                slave.kill()
            try:
                os.unlink(PORT_FILE)
            except OSError:
                pass

    passed = sum(1 for _, ok, _ in RESULTS if ok)
    print("\n" + "=" * 62)
    print(" 结果: %d/%d PASS" % (passed, len(RESULTS)))
    print("=" * 62, flush=True)
    return 0 if passed == len(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
