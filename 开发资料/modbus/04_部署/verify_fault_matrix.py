#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
异常应答矩阵自测（验的是「从站夹具演得像不像」）
=================================================
不验上层 Qt，只验模拟从站在每种故障模式下**落线的字节**是否符合预期。

为什么要有这一层：
    主板方那份 Q1~Q11 没回之前，屏侧的异常处理只能算"机制对、行为未验"。
    我们把主板**每一种可能的回答**都做成一个模式；但如果夹具本身演错了
    （比如口口声声"静默丢弃"，实际还在回异常码），那么"已验证"就是假的，
    比没验更糟 —— 会让人以为已经覆盖了。所以先验夹具。

    T1~T8 验"局部发作"类：只掐非法请求，合法请求照常（链路保持健康）。
    T9~T15 验"链路劣化"类：半帧、CRC 错、粘帧、迟到、垃圾字节。
    T16    回归：w_ 前缀只对写生效，读不受影响。

用法:
    python3 verify_fault_matrix.py          # 全跑
    python3 verify_fault_matrix.py -v       # 打印每帧十六进制
退出码 0 = 全 PASS，1 = 有 FAIL。
"""

import argparse
import os
import select
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SLAVE_DIR = os.path.join(os.path.dirname(HERE), "01_模拟从站")
SLAVE = os.path.join(SLAVE_DIR, "rtu_slave_pty.py")
FAULT_FILE = os.path.join(SLAVE_DIR, "_fault.txt")
PORT_FILE = os.path.join(SLAVE_DIR, "_rtu_port.txt")
UNIT = 1
VERBOSE = False


# ---------------------------------------------------------------- 帧工具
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


def split_ok(buf):
    """把一段字节尽量切成 CRC 合法的帧（不要求长度"应该"是多少，只认 CRC）。"""
    frames, pos = [], 0
    while pos + 4 <= len(buf):
        got = None
        for L in range(4, len(buf) - pos + 1):
            body = buf[pos:pos + L - 2]
            if crc16(body) == (buf[pos + L - 2] | (buf[pos + L - 1] << 8)):
                got = L
                break
        if got is None:
            break
        frames.append(buf[pos:pos + got])
        pos += got
    return frames


def collect(fd, wait):
    """收 wait 秒内所有字节，返回 (首字节延迟 or None, 全部字节)。不做任何过滤。"""
    buf, t0, first = b"", time.time(), None
    while time.time() - t0 < wait:
        r, _, _ = select.select([fd], [], [], 0.01)
        if r:
            chunk = os.read(fd, 512)
            if chunk:
                if first is None:
                    first = time.time() - t0
                buf += chunk
    return first, buf


def drain(fd):
    """把缓冲清干净，避免上一个用例的残留污染下一个。"""
    while True:
        r, _, _ = select.select([fd], [], [], 0.05)
        if not r:
            return
        if not os.read(fd, 512):
            return


def set_fault(mode):
    with open(FAULT_FILE, "w", encoding="utf-8") as f:
        f.write(mode + "\n")
    time.sleep(0.45)                      # 从站每 300 ms 读一次文件


RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, ok, detail))
    print("  %s %s%s" % ("PASS" if ok else "FAIL", name,
                         ("  — " + detail) if detail else ""), flush=True)
    return ok


def show(tag, raw):
    if VERBOSE:
        print("      %s %s" % (tag, raw.hex(" ") if raw else "(无)"))


# 常用请求
READ8    = bytes([0x03, 0x01, 0x00, 0x00, 0x08])   # 读 0x0100 共 8 字 → 正常响应 21 字节
READ_BAD = bytes([0x03, 0x99, 0x99, 0x00, 0x01])   # 非法地址
WRITE_BADVAL = bytes([0x06, 0x00, 0x39, 0x00, 0x00])  # 密码 0 = 超范围（LIMITS 1~9999）
WRITE_CLAMP  = bytes([0x06, 0x00, 0x38, 0x00, 0xC8])  # 背光 200 min → 应夹到 60
WRITE_OK     = bytes([0x06, 0x00, 0x1D, 0x00, 0x10])  # 装置复归（合法）


def main():
    global VERBOSE
    ap = argparse.ArgumentParser()
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    VERBOSE = args.verbose

    if not os.path.exists(SLAVE):
        print("[ERR] 找不到从站脚本: %s" % SLAVE)
        return 1
    set_fault("none")

    print("=" * 66)
    print(" 异常应答矩阵自测（虚拟串口从站）")
    print(" 共 %d 种模式，验的是「夹具演得像不像」，不是上层 Qt"
          % (len([]) or 17))
    print("=" * 66, flush=True)

    # stdin 必须断开：本脚本常被 `bash -s < x.sh` 喂进来，从站继承 stdin 会吃掉脚本
    # ★ 先删旧的端口文件：它是上一个从站留下的，里面的 /dev/pts/N 早随进程退出失效了，
    #   只判断"文件存在"会读到陈旧路径 → os.open 直接 ENOENT（踩过）。
    try:
        os.unlink(PORT_FILE)
    except OSError:
        pass
    slave = subprocess.Popen([sys.executable, SLAVE, "--quiet", "--fault", "none"],
                             stdin=subprocess.DEVNULL)
    port = None
    for _ in range(80):
        time.sleep(0.1)
        # 文件存在还不够，里面那个 /dev/pts/N 必须真的存在（从站已 openpty 完成）
        if os.path.exists(PORT_FILE):
            txt = open(PORT_FILE, encoding="utf-8").read().strip()
            if txt and os.path.exists(txt):
                port = txt
                break
    if not port:
        slave.kill()
        print("[ERR] 从站没给出虚拟串口路径")
        return 1
    print(" 虚拟串口: %s\n" % port, flush=True)

    try:
        import tty
        fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(fd)
        drain(fd)

        # ================= 一、局部发作类：只掐非法请求 =================
        print(" 【一】局部发作类 —— 合法请求必须照常应答（否则链路会被判中断）")

        # T1 pickysilent：非法地址静默丢弃
        set_fault("pickysilent")
        drain(fd)
        os.write(fd, build(READ_BAD))
        _, raw = collect(fd, 0.4)
        show("RX", raw)
        check("T1 pickysilent: 非法读 → 无任何回包", not raw,
              "收到 %d 字节（应静默）" % len(raw))

        # T2 pickysilent：合法读仍然正常（这是关键 —— 链路不能被掐死）
        drain(fd)
        os.write(fd, build(READ8))
        _, raw = collect(fd, 0.4)
        show("RX", raw)
        fr = split_ok(raw)
        check("T2 pickysilent: 合法读 → 正常应答（链路保持健康）",
              len(fr) == 1 and fr[0][1] == 0x03 and fr[0][2] == 16,
              "回帧=%d 帧长=%d" % (len(fr), len(raw)))

        # T3 clamp：超范围写入被夹到边界后接受
        set_fault("clamp")
        drain(fd)
        os.write(fd, build(WRITE_CLAMP))
        _, raw = collect(fd, 0.4)
        show("RX", raw)
        fr = split_ok(raw)
        # 注意 split_ok 返回的是**完整帧**（含 addr + CRC），不是 PDU：
        #   [0]=addr [1]=fc [2..3]=addr [4..5]=val [6..7]=crc
        ok = (len(fr) == 1 and fr[0][1] == 0x06
              and ((fr[0][2] << 8) | fr[0][3]) == 0x0038
              and ((fr[0][4] << 8) | fr[0][5]) == 60)
        check("T3 clamp: 写 0x0038=200 → 回显 60（夹到上限）", ok,
              fr[0].hex(" ") if fr else "无回帧")

        # T4 all_exc03：地址错也回 0x03（而不是 0x02）
        set_fault("all_exc03")
        drain(fd)
        os.write(fd, build(READ_BAD))
        _, raw = collect(fd, 0.4)
        show("RX", raw)
        fr = split_ok(raw)
        ok = len(fr) == 1 and fr[0][1] == 0x83 and fr[0][2] == 0x03
        check("T4 all_exc03: 非法地址 → 0x83/0x03（分不清地址错与值错）", ok,
              fr[0].hex(" ") if fr else "无回帧")

        # T5 exc04：闭锁不满足
        set_fault("exc04")
        drain(fd)
        os.write(fd, build(WRITE_BADVAL))
        _, raw = collect(fd, 0.4)
        show("RX", raw)
        fr = split_ok(raw)
        ok = len(fr) == 1 and fr[0][1] == 0x86 and fr[0][2] == 0x04
        check("T5 exc04: 非法写 → 0x86/0x04（设备故障）", ok,
              fr[0].hex(" ") if fr else "无回帧")

        # T6 exc06：忙
        set_fault("exc06")
        drain(fd)
        os.write(fd, build(WRITE_BADVAL))
        _, raw = collect(fd, 0.4)
        show("RX", raw)
        fr = split_ok(raw)
        ok = len(fr) == 1 and fr[0][1] == 0x86 and fr[0][2] == 0x06
        check("T6 exc06: 非法写 → 0x86/0x06（主板忙）", ok,
              fr[0].hex(" ") if fr else "无回帧")

        # ================= 二、链路劣化类 =================
        print("\n 【二】链路劣化类 —— 真 485 上天天遇到，但以前没法复现")

        # T7 slow300：在超时以内，主站不该误判
        # ★ 延迟要看**首字节到达时刻**（collect 的第一个返回值），
        #   不能用"从发出到收集窗口结束"——那恒等于窗口长度，测不出东西。
        set_fault("slow300")
        drain(fd)
        os.write(fd, build(READ8))
        first, raw = collect(fd, 0.9)
        show("RX", raw)
        fr = split_ok(raw)
        ms = (first or 0) * 1000
        check("T7 slow300: 应答延迟 ~300ms 但内容正常",
              len(fr) == 1 and 250 <= ms <= 600, "首字节 %.0f ms" % ms)

        # T8 slow800：超过主站 500ms 超时 → 产生迟到帧（上层事务校验的试金石）
        set_fault("slow800")
        drain(fd)
        os.write(fd, build(READ8))
        first, raw = collect(fd, 1.3)
        show("RX", raw)
        fr = split_ok(raw)
        ms = (first or 0) * 1000
        check("T8 slow800: 应答延迟 ~800ms（> 主站超时 500ms）",
              len(fr) == 1 and ms >= 750, "首字节 %.0f ms" % ms)

        # T8b slowrand：每 5 帧里连续 2 帧慢 —— 只有这种"连续慢"才会产生
        #     能撞上在途请求的迟到帧（单帧慢的话下一帧早就回了，撞不上）
        set_fault("slowrand")
        drain(fd)
        delays = []
        for _ in range(5):
            os.write(fd, build(READ8))
            f1, raw = collect(fd, 1.0)
            delays.append(round((f1 or 0) * 1000))
            drain(fd)
        slow_n = sum(1 for d in delays if d >= 750)
        check("T8b slowrand: 5 帧里有连续 2 帧慢（持续干扰）",
              2 <= slow_n <= 3, "各帧首字节: %s ms" % delays)

        # T9 halfframe：只回一半
        set_fault("halfframe")
        drain(fd)
        os.write(fd, build(READ8))
        _, raw = collect(fd, 0.5)
        show("RX", raw)
        full = 3 + 16 + 2                    # addr fc n data×16 crc×2 = 21
        check("T9 halfframe: 只回约一半字节，CRC 不成立",
              len(raw) < full and len(split_ok(raw)) == 0,
              "收到 %d 字节 / 完整应为 %d" % (len(raw), full))

        # T10 badcrc：内容对、CRC 字节序反
        set_fault("badcrc")
        drain(fd)
        os.write(fd, build(READ8))
        _, raw = collect(fd, 0.5)
        show("RX", raw)
        ok_len = len(raw) == full
        crc_bad = len(split_ok(raw)) == 0
        # 把最后两字节换回来，CRC 应该就对了 —— 证明"只有 CRC 被动过"
        swapped = (raw[:-2] + bytes([raw[-1], raw[-2]])) if len(raw) >= 2 else b""
        content_ok = bool(swapped) and len(split_ok(swapped)) == 1
        check("T10 badcrc: 帧长正确但 CRC 校验失败（主站必须丢弃）",
              ok_len and crc_bad and content_ok,
              "长度=%s CRC错=%s 换回后内容对=%s"
              % (ok_len, crc_bad, content_ok))

        # T11 sticky：同一帧连发两遍，中间无静默
        set_fault("sticky")
        drain(fd)
        os.write(fd, build(READ8))
        _, raw = collect(fd, 0.5)
        show("RX", raw)
        fr = split_ok(raw)
        check("T11 sticky: 收到两帧粘连（验主站逐长度兜底重切）",
              len(fr) == 2 and fr[0] == fr[1], "切出 %d 帧" % len(fr))

        # T12 garbage：垃圾字节
        set_fault("garbage")
        drain(fd)
        os.write(fd, build(READ8))
        _, raw = collect(fd, 0.5)
        show("RX", raw)
        check("T12 garbage: 收到垃圾字节，切不出合法帧",
              bool(raw) and len(split_ok(raw)) == 0, "收到 %d 字节" % len(raw))

        # ================= 三、回归：w_ 前缀只掐写 =================
        print("\n 【三】回归 —— w_ 前缀必须只影响写，读照旧")

        # T13 w_exc03
        set_fault("w_exc03")
        drain(fd)
        os.write(fd, build(WRITE_OK))
        _, raw_w = collect(fd, 0.4)
        show("RX", raw_w)
        frw = split_ok(raw_w)
        ok_w = len(frw) == 1 and frw[0][1] == 0x86 and frw[0][2] == 0x03
        drain(fd)
        os.write(fd, build(READ8))
        _, raw_r = collect(fd, 0.4)
        show("RX", raw_r)
        frr = split_ok(raw_r)
        ok_r = len(frr) == 1 and frr[0][1] == 0x03
        check("T13 w_exc03: 写回 0x03 且读仍正常", ok_w and ok_r,
              "写=%s 读=%s" % (frw[0].hex(" ") if frw else "无",
                              "正常" if ok_r else "异常"))

        # T14 w_pickysilent：非法写静默，读正常
        set_fault("w_pickysilent")
        drain(fd)
        os.write(fd, build(WRITE_BADVAL))
        _, raw_w = collect(fd, 0.4)
        show("RX", raw_w)
        drain(fd)
        os.write(fd, build(READ8))
        _, raw_r = collect(fd, 0.4)
        show("RX", raw_r)
        frr = split_ok(raw_r)
        check("T14 w_pickysilent: 非法写无回包，读仍正常",
              not raw_w and len(frr) == 1 and frr[0][1] == 0x03,
              "写收到 %d 字节 / 读%s" % (len(raw_w), "正常" if frr else "异常"))

        # T15 正常模式回归：合法写 + 合法读都要通
        set_fault("none")
        drain(fd)
        os.write(fd, build(WRITE_OK))
        _, raw_w = collect(fd, 0.4)
        show("RX", raw_w)
        ok_w = split_ok(raw_w) and split_ok(raw_w)[0][1] == 0x06
        drain(fd)
        os.write(fd, build(READ8))
        _, raw_r = collect(fd, 0.4)
        show("RX", raw_r)
        ok_r = len(split_ok(raw_r)) == 1 and split_ok(raw_r)[0][1] == 0x03
        check("T15 none: 合法写 + 合法读 均正常（基线回归）", bool(ok_w) and ok_r)

        os.close(fd)
    finally:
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
    print("\n" + "=" * 66)
    print(" 结果: %d/%d PASS" % (passed, len(RESULTS)))
    print("=" * 66, flush=True)
    return 0 if passed == len(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
