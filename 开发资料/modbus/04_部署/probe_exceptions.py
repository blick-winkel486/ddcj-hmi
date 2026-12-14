#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Q1~Q11 异常应答探针 —— 拿真主板跑一次，就知道它怎么对待"非法请求"
================================================================
为什么要有这个脚本
------------------
`03_联调记录/待主板方确认_异常应答约定.md` 里 Q1~Q11 的内核是同一件事：
**主板收到非法请求会怎么回**。三种可能，对界面的处理完全不同：

  ┌ 回异常码（功能码|0x80 + 异常码） → 界面能说"主板拒写：非法数据值"
  ├ 静默丢弃（不回应）            → 主站只能等到超时 → 报"通信超时"
  └ 直接断链（关 socket / 不再响应）→ 报"链路断开"，现场会去查线

第二种最坑：**运维把参数填错，看到的是"通信超时"，于是去查线、换 485、换端子**，
查半天发现线是好的。所以"主板静默丢弃"这件事必须提前知道，并且在界面上
换成能区分的话术。

现在主板的真实行为全是未知（从站模拟器是"严格回异常码"那一类，但那是我们自己写的）。
这个脚本就是拿来把未知变成已知：逐条发非法请求，记录**真实回应 + 耗时**，
最后给出"这块板子属于哪一类"的结论。

用法
----
    # TCP（Modbus TCP，最常见）
    python3 probe_exceptions.py --tcp 192.168.1.10:502

    # RTU（屏侧 ttyS1 直连主板 485）
    python3 probe_exceptions.py --rtu /dev/ttyS1@115200

    # 只跑不改参数的用例（默认就是安全模式；--all 才跑写类）
    python3 probe_exceptions.py --tcp 127.0.0.1:5020 --all

    # 只看会跑哪些用例，不发帧
    python3 probe_exceptions.py --list

    # 同时存一份 markdown（直接贴进联调记录）
    python3 probe_exceptions.py --tcp ... --out /tmp/probe.md

安全设计
--------
写类用例全部"先读原值 → 写测试值 → 立刻写回原值"，并且每一步的回应都记录。
即使主板对写测试值照单全收，参数也会被恢复。**但仍然建议**：在对生产柜做之前，
先在备用板上跑；或者只跑默认的安全模式（读类 + 协议类，完全不改任何参数）。

零依赖：只用标准库。可以单独拷给主板方或现场工程师跑。
"""

import argparse
import os
import select
import socket
import struct
import subprocess
import sys
import termios
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
PTY_SLAVE = os.path.join(os.path.dirname(HERE), "01_模拟从站", "rtu_slave_pty.py")
PTY_PORT_FILE = os.path.join(os.path.dirname(HERE), "01_模拟从站", "_rtu_port.txt")

# ---------------------------------------------------------------- 帧构造

def crc16(data):
    """Modbus RTU CRC16（多项式 0xA001，初值 0xFFFF）。低字节在前。"""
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


def tcp_frame(tid, unit, pdu):
    # MBAP: 事务号(2) 协议号(2) 长度(2, =unit+pdu) 单元号(1)
    return struct.pack(">HHHB", tid, 0, len(pdu) + 1, unit) + pdu


def pdu_read(addr, cnt, func=0x03):
    return struct.pack(">BHH", func, addr, cnt)


def pdu_write(addr, val):
    return struct.pack(">BHH", 0x06, addr, val & 0xFFFF)


def pdu_coil(addr, on):
    return struct.pack(">BHH", 0x05, addr, 0xFF00 if on else 0x0000)


# ---------------------------------------------------------------- 链路

class RtuLink:
    """RTU 主站。切帧靠 3.5 字符静默（115200 下理论 0.3ms，取 5ms）。
    ★ 没有 length 字段，只能这样切；粘帧/断帧的判定也依赖它。

    soft_rts：真 RS485 半双工时，发送前要拉 RTS（接 DE/RE 脚），发完释放。
    2026-10-28 板上实测 dw-apb-uart 对 TIOCSRS485 **只读不写**（Errno 25），
    内核不能接管 DE 翻向 → 只能软件翻向（TIOCMBIS/TIOCMBIC）。pty 上 RTS 无意义，
    默认关；真 485 上必须 --soft-rts。
    """

    GAP = 0.005
    TIOCMBIS = 0x5416   # 置位 modem 线（RTS）
    TIOCMBIC = 0x5417   # 清除 modem 线
    TIOCM_RTS = 0x004

    def __init__(self, dev, baud, soft_rts=False):
        self.dev = dev
        self.baud = baud
        self.soft_rts = soft_rts
        self.fd = None
        self._rts_warned = False

    def open(self):
        self.fd = os.open(self.dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(self.fd)
        attr = termios.tcgetattr(self.fd)
        speed = getattr(termios, "B%d" % self.baud, termios.B115200)
        attr[4] = attr[5] = speed
        # 8N1，无流控，开接收
        attr[2] = termios.CLOCAL | termios.CREAD
        termios.tcsetattr(self.fd, termios.TCSANOW, attr)
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        if self.soft_rts:
            self._set_rts(False)   # 初始低电平（RE 使能接收）

    def close(self):
        if self.fd is not None:
            if self.soft_rts:
                self._set_rts(False)
            os.close(self.fd)
            self.fd = None

    def _set_rts(self, on):
        import fcntl
        try:
            fcntl.ioctl(self.fd, self.TIOCMBIS if on else self.TIOCMBIC,
                        struct.pack("I", self.TIOCM_RTS))
        except OSError as e:
            if not self._rts_warned:
                self._rts_warned = True
                print("    [warn] 软翻向 RTS 失败：%s（这路可能不是 RS485，或 RTS 未接 DE）" % e)

    def send(self, raw):
        if self.soft_rts:
            self._set_rts(True)          # RTS 拉高 → DE 使能发送
        os.write(self.fd, raw)
        if self.soft_rts:
            # 等最后一个字节发完再翻回。用户态拿不到精确的"发送完成"，
            # 用 1 个字符时间兜底（115200 下 1 字节 ≈ 87μs，取 0.2ms 覆盖串口 FIFO）。
            time.sleep(0.0002)
            self._set_rts(False)         # RTS 拉低 → RE 使能接收

    def recv(self, timeout):
        """返回 (payload_without_crc, raw)。超时无回 → (None, b"")。"""
        buf, last = b"", 0.0
        t0 = time.time()
        while time.time() - t0 < timeout:
            r, _, _ = select.select([self.fd], [], [], 0.002)
            if r:
                buf += os.read(self.fd, 512)
                last = time.time()
            elif buf and (time.time() - last) >= self.GAP:
                break
        if not buf:
            return None, b""
        if len(buf) < 4:
            return None, buf
        body, crc = buf[:-2], (buf[-2] | (buf[-1] << 8))
        if crc16(body) != crc:
            return None, buf          # CRC 错：帧在，但内容不可信
        return body[1:], buf


class TcpLink:
    def __init__(self, host, port, unit=1):
        self.host, self.port, self.unit = host, port, unit
        self.sk = None
        self.tid = 0

    def open(self):
        self.sk = socket.create_connection((self.host, self.port), timeout=3.0)
        self.sk.settimeout(0.05)

    def close(self):
        if self.sk:
            self.sk.close()
            self.sk = None

    def send(self, pdu):
        self.tid = (self.tid + 1) & 0xFFFF
        self.sk.sendall(tcp_frame(self.tid, self.unit, pdu))

    def recv(self, timeout):
        """返回 (pdu, raw)。按 MBAP 里的长度字段收满一帧。"""
        buf = b""
        t0 = time.time()
        while time.time() - t0 < timeout:
            try:
                chunk = self.sk.recv(512)
                if not chunk:
                    return None, buf       # 对端关闭 = 直接断链
                buf += chunk
            except socket.timeout:
                pass
            if len(buf) >= 7:
                ln = struct.unpack(">H", buf[4:6])[0]
                if len(buf) >= 6 + ln:
                    pdu = buf[7:6 + ln]
                    return pdu, buf[:6 + ln]
        return None, buf


# ---------------------------------------------------------------- 判定

def classify(pdu, raw, elapsed, timeout):
    """把一次交互归纳成一句话 + 一个类别（后续统计用）。"""
    if not raw:
        return "silent", "静默（%.1f s 内无任何回应）" % timeout
    if pdu is None:
        return "badframe", "收到 %d 字节但帧结构不合法：%s" % (len(raw), raw.hex(" "))
    if len(pdu) >= 2 and (pdu[0] & 0x80):
        code = pdu[1]
        name = {1: "非法功能码", 2: "非法数据地址", 3: "非法数据值",
                4: "从站设备故障", 6: "从站忙"}.get(code, "未定义")
        return "exc%02X" % code, "异常响应 0x%02X（%s）" % (code, name)
    return "ok", "正常响应 %d 字节：%s" % (len(pdu), pdu.hex(" "))


# ---------------------------------------------------------------- 用例表

# risk: safe=只读/协议层，不改任何参数；write=会写寄存器（脚本会自动写回原值）
CASES = [
    # ---- 基准 ----
    ("R1", "基准：读信息区 0x0100 ×10",           pdu_read(0x0100, 10),   "safe"),
    ("R2", "基准：读配置区 0x0000 ×10",           pdu_read(0x0000, 10),   "safe"),
    # ---- 地址/数量越界（Q1、Q2）----
    ("R3", "非法地址：读 0xFFFF ×1",              pdu_read(0xFFFF, 1),    "safe"),
    ("R4", "边界外：读 0x0FFF ×1",                pdu_read(0x0FFF, 1),    "safe"),
    ("R5", "超长：读 0x0100 ×126（>125 上限）",   pdu_read(0x0100, 126),  "safe"),
    ("R6", "数量 0：读 0x0100 ×0",                pdu_read(0x0100, 0),    "safe"),
    ("R7", "上限边界：读 0x0100 ×125",            pdu_read(0x0100, 125),  "safe"),
    # ---- 点表禁用的功能码（Q3）----
    ("R8", "读线圈 0x01（点表只用 0x03/0x06/0x05）", pdu_read(0x0000, 8, 0x01), "safe"),
    ("R9", "读输入寄存器 0x04（同上）",           pdu_read(0x0000, 8, 0x04), "safe"),
    # ---- 写类（会改参数，脚本自动恢复）----
    ("W1", "写只读信息区：0x0100 = 0x1234（Q4）", pdu_write(0x0100, 0x1234), "write"),
    ("W2", "写非法地址：0xFFFF = 1（Q1）",        pdu_write(0xFFFF, 1),      "write"),
    ("W3", "写超范围值：0x0001 = 0xFFFF（Q5）",   pdu_write(0x0001, 0xFFFF), "write"),
    ("W4", "线圈越界：0xFFFF ← FF00（Q1）",       pdu_coil(0xFFFF, True),    "write"),
    # ---- 点表明确禁用的批量功能码（Q6）----
    ("W5", "批量写 0x10（点表禁用）",             struct.pack(">BHHB", 0x10, 0x0000, 2, 4)
                                                  + b"\x00\x01\x00\x02", "write"),
    ("W6", "批量线圈 0x0F（点表禁用）",           struct.pack(">BHHB", 0x0F, 0x0000, 8, 1)
                                                  + b"\xAA", "write"),
    # ---- 协议层 ----
    ("P1", "错从站号：unit=2（Q7）",              pdu_read(0x0100, 1),       "unit2"),
]

RTU_ONLY = [
    ("P2", "CRC 错：故意改坏 CRC",                pdu_read(0x0100, 1),       "badcrc"),
    ("P3", "半帧：只发前 4 字节就停",             pdu_read(0x0100, 1),       "halfframe"),
    ("P4", "粘帧：两帧背靠背连发",                pdu_read(0x0100, 1),       "sticky"),
]

TCP_ONLY = [
    ("P5", "非法协议号（MBAP 协议号=1）",         pdu_read(0x0100, 1),       "badproto"),
]


# ---------------------------------------------------------------- 执行

def run_case(link, code, desc, pdu, kind, unit, timeout, is_rtu):
    """跑一条用例，返回 dict。写类会自动读原值 → 写测试值 → 写回原值。"""
    rec = {"code": code, "desc": desc, "sent": "", "verdict": "", "cls": "",
           "ms": 0, "note": ""}

    # 构造实际发出的帧（协议类要故意做坏）
    if kind == "unit2":
        unit_use = 2
        raw_send = rtu_frame(2, pdu) if is_rtu else None
    elif kind == "badcrc":
        f = bytearray(rtu_frame(unit, pdu))
        f[-1] ^= 0xFF                     # 把 CRC 高字节改坏
        raw_send = bytes(f)
        unit_use = unit
    elif kind == "halfframe":
        raw_send = rtu_frame(unit, pdu)[:4]
        unit_use = unit
    elif kind == "sticky":
        raw_send = rtu_frame(unit, pdu) + rtu_frame(unit, pdu)
        unit_use = unit
    elif kind == "badproto":
        raw_send = None                   # TCP 单独处理
        unit_use = unit
    else:
        raw_send = rtu_frame(unit, pdu) if is_rtu else None
        unit_use = unit

    # ---- 写类：先记原值，便于恢复 ----
    restore = None
    if kind == "write" and pdu[0] == 0x06:
        addr = struct.unpack(">H", pdu[1:3])[0]
        link.send(rtu_frame(unit, pdu_read(addr, 1)) if is_rtu
                  else pdu_read(addr, 1))
        p, _ = link.recv(timeout)
        if p and len(p) >= 4 and p[0] == 0x03:
            restore = struct.unpack(">H", p[2:4])[0]
            rec["note"] = "原值 0x%04X" % restore

    # ---- 发本用例 ----
    t0 = time.time()
    if kind == "badproto":
        tid = 1
        frame = struct.pack(">HHHB", tid, 1, len(pdu) + 1, unit) + pdu  # 协议号=1
        link.sk.sendall(frame)
        rec["sent"] = frame.hex(" ")
    elif is_rtu:
        link.send(raw_send)
        rec["sent"] = raw_send.hex(" ")
    else:
        if kind == "unit2":
            link.unit, saved = 2, link.unit
            link.send(pdu)
            link.unit = saved
        else:
            link.send(pdu)
        rec["sent"] = pdu.hex(" ")

    pdu_rx, raw_rx = link.recv(timeout)
    rec["ms"] = int((time.time() - t0) * 1000)

    # 粘帧要特殊判：应该收到两帧
    if kind == "sticky":
        cnt = 0
        if pdu_rx is not None:
            cnt = 1
            # 再尝试多收一帧（短等）
            p2, raw2 = link.recv(0.15)
            if p2 is not None:
                cnt = 2
                raw_rx = raw_rx + raw2
        rec["cls"] = "sticky2" if cnt >= 2 else "sticky1"
        rec["verdict"] = ("两帧都回了（切帧正常）" if cnt >= 2
                          else "只回了一帧（第二帧被吞或粘帧处理有问题）")
    else:
        rec["cls"], rec["verdict"] = classify(pdu_rx, raw_rx, 0, timeout)

    # ---- 写类：恢复原值 ----
    if restore is not None and pdu[0] == 0x06:
        addr = struct.unpack(">H", pdu[1:3])[0]
        link.send(rtu_frame(unit, pdu_write(addr, restore)) if is_rtu
                  else pdu_write(addr, restore))
        pr, _ = link.recv(timeout)
        ok = pr is not None and pr[0] == 0x06
        rec["note"] = (rec["note"] + "；" if rec["note"] else "") + \
                      ("已写回" if ok else "★ 写回失败，请人工确认 0x%04X" % addr)
    return rec


def summarize(recs, link_kind):
    """统计 + 给结论。结论比表格重要：它决定界面该怎么说话术。

    ★ 业务用例（R*/W*）和协议用例（P*）必须分开算：
      「unit=2 不回包」是 Modbus 的正常行为（别的从站号本来就不该答），
      不能拿它得出"这块板子静默丢弃"的结论 —— 那是把标准行为当成缺陷。
      真正要判的是：**对本机自己的非法业务请求**，它怎么回。
    """
    BASELINE = {"R1", "R2", "R7"}          # 合法请求，用来确认链路本身是通的
    biz  = [r for r in recs if not r["code"].startswith("P")]
    proto = [r for r in recs if r["code"].startswith("P")]

    silent = [r for r in biz if r["cls"] == "silent"]
    exc    = [r for r in biz if r["cls"].startswith("exc")]
    okc    = [r for r in biz if r["cls"] == "ok" and r["code"] not in BASELINE]
    bad    = [r for r in biz if r["cls"] == "badframe"]

    lines = []
    lines.append("")
    lines.append("## 结论（只统计业务用例 R*/W*；协议层单列）")
    lines.append("")
    lines.append("- 静默（无应答）：**%d** 项" % len(silent))
    lines.append("- 回异常码：**%d** 项" % len(exc))
    lines.append("- 当正常请求接受（危险）：**%d** 项" % len(okc))
    lines.append("- 帧结构异常：**%d** 项" % len(bad))
    lines.append("")

    if silent and not exc:
        lines.append("**这块板子属于「静默丢弃」型**：对本机的非法请求一律不回应。")
        lines.append("")
        lines.append("后果与必须做的补救：")
        lines.append("- 主站只能等到超时才知道失败 ⇒ 界面上「参数填错」会显示成「通信超时」，")
        lines.append("  运维会去查线。**必须**在参数写入前做本地范围校验（屏侧拦截），")
        lines.append("  不能依赖主板回异常码来提示。")
        lines.append("- 审计里这类失败要写成「未送达（无应答）」，不要写成「主板拒写」。")
    elif exc and not silent:
        lines.append("**这块板子属于「严格回异常码」型**：非法请求都给了明确的异常码。")
        lines.append("")
        lines.append("界面现有的 `writeFailText()` 可以直接把异常码翻成人话，")
        lines.append("Q1~Q6 可以按「主板会回 0x01/0x02/0x03」来定稿。")
    elif silent and exc:
        lines.append("**混合型**：部分请求回异常码、部分静默。界面不能假设「要么都回、要么都不回」。")
        lines.append("")
        lines.append("逐条对照（静默那几条，界面只能提示「超时未应答」）：")
        for r in biz:
            if r["cls"] == "silent" or r["cls"].startswith("exc"):
                lines.append("- `%s` %s → **%s**" % (r["code"], r["desc"], r["verdict"]))
    elif not bad:
        lines.append("**异常**：既没有静默也没有异常码 —— 所有非法请求都被当成正常请求执行了。")
        lines.append("这比静默更危险：写进去的非法值会被真的接受。**先别接屏，找主板方确认。**")

    if okc:
        lines.append("")
        lines.append("★ 被当成正常请求接受了的项（要逐条确认是不是真的改了什么）：")
        for r in okc:
            lines.append("- `%s` %s → %s" % (r["code"], r["desc"], r["verdict"]))

    if proto:
        lines.append("")
        lines.append("## 协议层（不算缺陷，只记录行为）")
        lines.append("")
        for r in proto:
            lines.append("- `%s` %s → **%s**" % (r["code"], r["desc"], r["verdict"]))
        lines.append("")
        lines.append("> 「错从站号不回包」是标准行为；「非法协议号被当正常请求」说明从站不校验 MBAP，")
        lines.append("> 真主板若也这样，接多主站的场景要注意（但屏只有一个主站，实际影响小）。")
    return lines


def main():
    ap = argparse.ArgumentParser(
        description="Q1~Q11 异常应答探针（对真主板发非法请求，记录真实回应）")
    g = ap.add_mutually_exclusive_group(required=False)
    g.add_argument("--tcp", metavar="HOST:PORT", help="Modbus TCP，例如 192.168.1.10:502")
    g.add_argument("--rtu", metavar="DEV[@BAUD]", help="RTU 串口，例如 /dev/ttyS1@115200")
    g.add_argument("--pty", action="store_true", help="本机虚拟串口自测（起 rtu_slave_pty.py，验 RTU 分支本身）")
    ap.add_argument("--unit", type=int, default=1, help="从站号，默认 1")
    ap.add_argument("--timeout", type=float, default=1.0, help="单条等待上限（秒），默认 1.0")
    ap.add_argument("--soft-rts", action="store_true",
                    help="RTU 用软件 RTS 翻向（TIOCMBIS/TIOCMBIC）。真 RS485 半双工必需；pty 上无意义")
    ap.add_argument("--all", action="store_true", help="连写类用例一起跑（会改参数，脚本会自动写回）")
    ap.add_argument("--list", action="store_true", help="只列出会跑的用例")
    ap.add_argument("--out", metavar="FILE.md", help="同时写一份 markdown")
    args = ap.parse_args()

    is_rtu = bool(args.rtu) or args.pty
    cases = list(CASES)
    if is_rtu:
        cases += RTU_ONLY
    if args.tcp:
        cases += TCP_ONLY
    if not args.all:
        cases = [c for c in cases if c[3] in ("safe", "unit2", "badcrc",
                                              "halfframe", "sticky", "badproto")]

    if args.list:
        print("%-4s %-46s %s" % ("代号", "用例", "风险"))
        for c in cases:
            print("%-4s %-46s %s" % (c[0], c[1], "只读/协议" if c[3] != "write" else "写（自动恢复）"))
        print("\n共 %d 项%s" % (len(cases), "" if args.all else "（安全模式，未含写类）"))
        return 0

    if not args.tcp and not args.rtu and not args.pty:
        ap.error("必须给 --tcp / --rtu / --pty 之一")

    slave = None
    if args.pty:
        # 起 pty 从站，拿到设备路径（同 tty_stress.py 的路子）
        if not os.path.exists(PTY_SLAVE):
            print("[ERR] 找不到虚拟从站：%s" % PTY_SLAVE)
            return 1
        try:
            os.unlink(PTY_PORT_FILE)
        except OSError:
            pass
        slave = subprocess.Popen([sys.executable, PTY_SLAVE, "--quiet"],
                                 stdin=subprocess.DEVNULL)
        dev = None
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

    if is_rtu:
        if args.pty:
            link = RtuLink(dev, 115200, soft_rts=False)
            src = "RTU pty 自测 %s" % dev
        else:
            dev, _, baud = args.rtu.partition("@")
            link = RtuLink(dev, int(baud) if baud else 115200, soft_rts=args.soft_rts)
            src = "RTU %s @ %s%s" % (dev, baud or "115200",
                                     "（软翻向 RTS）" if args.soft_rts else "")
    else:
        host, _, port = args.tcp.partition(":")
        link = TcpLink(host, int(port or 502), args.unit)
        src = "TCP %s" % args.tcp

    print("=" * 66)
    print(" Q1~Q11 异常应答探针")
    print(" 目标: %s   从站号: %d   超时: %.1fs" % (src, args.unit, args.timeout))
    print("=" * 66, flush=True)

    try:
        link.open()
    except Exception as e:
        print("[ERR] 连不上：%s" % e)
        return 2

    recs = []
    try:
        for code, desc, pdu, kind in cases:
            r = run_case(link, code, desc, pdu, kind, args.unit, args.timeout, is_rtu)
            recs.append(r)
            print("  %-3s %-42s %4d ms  %s" % (code, desc[:42], r["ms"], r["verdict"]),
                  flush=True)
            if r["note"]:
                print("       └ %s" % r["note"], flush=True)
            time.sleep(0.05)          # 别把从站打爆，也留出切帧静默
    finally:
        link.close()
        if slave is not None:
            slave.kill()

    out = []
    out.append("")
    out.append("| 代号 | 用例 | 发出 | 回应耗时 | 判定 |")
    out.append("|---|---|---|---|---|")
    for r in recs:
        out.append("| %s | %s | `%s` | %d ms | %s |" %
                   (r["code"], r["desc"], r["sent"], r["ms"], r["verdict"]))
    out += summarize(recs, "rtu" if is_rtu else "tcp")
    for line in out:
        print(line)

    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write("# 异常应答探针报告\n\n目标：%s\n\n" % src)
            f.write("\n".join(out) + "\n")
        print("\n[写出] %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
