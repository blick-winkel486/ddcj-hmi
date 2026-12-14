#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
RTU 帧级解码器 —— 把一串字节变成一句人话
==========================================
接真 `ttyS1` 那天第一个要用的工具。

排障时手上的东西通常是这几种之一：
    · qInfo 打出来的一行 hex
    · 主板方给的一段日志（可能是 "TX: 01 03 ..." 这种带方向的）
    · 一份逻辑分析仪 / USB-485 监听器导出的裸字节
自己肉眼对 CRC、数地址、算长度，慢且容易数错一格。
这个脚本吃进去，逐帧吐出：从站号、功能码、寄存器范围、数值、点表字段名、CRC 对不对。

用法
----
    # 单段 hex（最常用）
    python3 rtu_decode.py --hex "01 03 00 00 00 30 45 C0"

    # 一整段日志文件，每行可带 TX/RX 前缀与时间戳
    python3 rtu_decode.py --file 联调日志.txt

    # 从管道读（cat dump.txt | ...）
    python3 rtu_decode.py --stdin

    # 被动监听真串口（见下方"注意事项"）
    python3 rtu_decode.py --serial /dev/ttyS1@115200 --seconds 30

注意事项（很重要，踩过）
------------------------
1. **半双工主从，同一时刻只有一个进程能占串口**。
   屏（主站）在跑的时候，`--serial` 打不开 `/dev/ttyS1`（忙）。
   要看线上的真实字节，只有两条路：
     a) 用 USB-485 监听器并在同一对线上（只听不发）；
     b) 先用 socat 把串口分流成两个 pty，屏连其中一个，本脚本读另一个：
          socat /dev/ttyS1,raw,echo=0,b115200 PTY,link=/tmp/rs485,raw,echo=0
        然后屏用 DDCJ_MODBUS=rtu:/tmp/rs485@115200，本脚本 --serial /tmp/rs485@115200
        （注意：两个读者抢同一 pty 的数据，严格来说 socat 也要 tee，仅应急用）
2. **CRC 是低字节在前**。这是 Modbus RTU 的规定，也是自己写 CRC 时最容易搞反的地方：
   算出的 16 位值要拆成 `lo, hi` 发出去。本脚本两种顺序都会试，并在输出里标明
   "CRC 字节序反了" —— 因为这是主板方实现经常出错的地方。
3. **3.5 字符静默是唯一的切帧依据，而字节流里没有时间**。
   所以逐字节"试"：从每个位置按功能码推断长度、验 CRC，通过才算一帧。
   CRC 是 16 位，误判概率 1/65536，对排障足够。
   `--serial` 模式则用真实到达时间切帧（这才看得到粘帧）。

退出码：0 全部解通；1 有解不开的字节（说明有半帧/垃圾/CRC 错）。
"""

import argparse
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)


# ============================================================ CRC
def crc16(data):
    """标准 Modbus CRC16（poly 0xA001，初值 0xFFFF）。返回 16 位整数。"""
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc & 0xFFFF


def crc_check(frame):
    """返回 (是否通过, 说明)。同时识别"高低字节写反"这种常见实现错误。"""
    if len(frame) < 3:
        return False, "太短"
    body, got = frame[:-2], frame[-2:]
    want = crc16(body)
    if got[0] == (want & 0xFF) and got[1] == (want >> 8):
        return True, "ok"
    if got[0] == (want >> 8) and got[1] == (want & 0xFF):
        return False, "★CRC 高低字节写反了（算出 %02X %02X，帧里是 %02X %02X）" % (
            want & 0xFF, want >> 8, got[0], got[1])
    return False, "校验失败（算出 %02X %02X，帧里是 %02X %02X）" % (
        want & 0xFF, want >> 8, got[0], got[1])


# ============================================================ 点表（借用验收工具那份）
try:
    import verify_point_table as PT
    _NAME = {}
    for addr, name, kind, dflt, rng, rw, note in PT.CFG_SPEC:
        _NAME[addr] = name
    for addr, name, kind, note in PT.INFO_SPEC:
        _NAME[addr] = name
    _COIL = {c: n for c, n, risk in PT.COIL_SPEC}
    HAVE_PT = True
    # 验收工具的 INFO_SPEC 只列"要人工看一眼"的关键项（12 点测温只列 A1），
    # 但解码时每个值都要有名字，否则一段 51 字的响应里有 11 个 "-"。
    for _k, _n in enumerate(["A1", "B1", "C1", "A2", "B2", "C2",
                             "A3", "B3", "C3", "A4", "B4", "C4"]):
        _NAME.setdefault(0x010B + _k, "T_" + _n)
except Exception:                                     # 点表不可用也要能解码
    _NAME, _COIL, HAVE_PT = {}, {}, False

# 区段名（用于显示"这段属于哪个区"）
AREAS = [
    (0x0000, 0x003B, "配置区"),
    (0x0100, 0x0132, "信息区"),
    (0x0200, 0x02A1, "事件区"),
    (0x0D00, 0x0D8D, "操作记录区"),
]


def area_of(addr):
    for lo, hi, name in AREAS:
        if lo <= addr <= hi:
            return name
    return "区外"


def field(addr):
    n = _NAME.get(addr)
    if n:
        return n
    if HAVE_PT:
        return "-"
    return "?"


def coil_name(c):
    return _COIL.get(c) or ("-%d" % c if c else "?")


# ============================================================ 帧长度推断
def candidate_lengths(buf, i):
    """给定缓冲区与起点，列出可能构成一帧的长度（按可能性排序）。

    Modbus 的帧长完全由 功能码 + 后面的计数字段 决定，没有统一的分隔符，
    所以只能"枚举可能性再让 CRC 裁决"。
    """
    if len(buf) - i < 4:
        return []
    fc = buf[i + 1]
    out = []

    if fc & 0x80:                                    # 异常响应：固定 5 字节
        out.append(5)
        return out

    if fc in (0x03, 0x04):
        # 请求：addr fc  addrH addrL  qtyH qtyL  crcL crcH  = 8
        out.append(8)
        # 响应：addr fc  bytecount data...  crc = 3 + bc + 2
        if len(buf) - i >= 3:
            out.append(3 + buf[i + 2] + 2)
        return out

    if fc in (0x05, 0x06):                           # 请求与响应都是 8 字节
        return [8]

    if fc == 0x10:                                    # 写多寄存器（点表禁用，解析留作只读排查）
        if len(buf) - i >= 7:
            qty = (buf[i + 4] << 8) | buf[i + 5]
            out.append(9 + 2 * qty)                  # 请求
        out.append(8)                                # 响应
        return out

    if fc == 0x0F:                                    # 写多线圈
        if len(buf) - i >= 7:
            qty = (buf[i + 4] << 8) | buf[i + 5]
            out.append(9 + (qty + 7) // 8)
        out.append(8)
        return out

    if fc in (0x01, 0x02):                            # 读线圈 / 读离散输入
        out.append(8)
        if len(buf) - i >= 3:
            out.append(3 + buf[i + 2] + 2)
        return out

    return out                                        # 未知功能码


def try_frame(buf, i):
    """在 i 处尝试切一帧。返回 (nbytes, crc_ok, note) 或 None。

    ★ CRC 校验不过时**不一律丢弃**，而是分三种情况处理 —— 排障时这三者
      含义完全不同，混在一起就没法定位：
        · CRC 高低字节写反 → 帧本身是对的，只是主板方把 lo/hi 发反了。
          这是最常见的一类实现错误，必须单独指出来（否则只会看到"整段解不开"）。
        · 0x05/0x06 固定 8 字节 → 长度无歧义，认这一帧并标红，能看清是哪笔写坏了。
        · 其他（长度也推不出来）→ 不认，交给上层当垃圾/半帧处理。
    """
    for n in candidate_lengths(buf, i):
        if n < 4 or i + n > len(buf):
            continue
        seg = buf[i:i + n]
        ok, note = crc_check(seg)
        if ok:
            return n, True, note
        if "写反" in note:
            return n, False, note
        if n == 8 and buf[i + 1] in (0x05, 0x06):
            return n, False, note
    return None


def split_frames(buf):
    """把一段字节切成帧。返回 (frames, junk_offsets)。

    frames: [(offset, bytes, crc_ok, crcnote)]
    解不出来的字节记进 junk：这才是排障的重点（半帧、垃圾、断流都在这儿）。
    """
    frames, junk = [], []
    i = 0
    while i < len(buf):
        r = try_frame(buf, i)
        if r:
            n, ok, note = r
            frames.append((i, bytes(buf[i:i + n]), ok, note))
            i += n
        else:
            junk.append(i)
            i += 1
    return frames, junk


# ============================================================ 人话化
def fmt_frame(frame, base=None):
    """把一帧翻译成一行人话。返回 (描述, 明细行列表)。

    base：读响应本身不带起始地址（协议如此），若知道这批响应是在答
    "从 0x____ 开始读 N 字"，传进来就能把每个值配上点表字段名。
    """
    addr, fc = frame[0], frame[1]
    detail = []

    if fc & 0x80:
        code = frame[2] if len(frame) > 2 else -1
        names = {
            1: "非法功能码",
            2: "非法数据地址（地址越界 / 点表没这一项）",
            3: "非法数据值（值超范围 / 只读区被写 / 写保护）",
            4: "从站设备故障（内部错误）",
            5: "确认（已接受，正在处理，需要继续轮询）",
            6: "从站设备忙（临时拒绝，可重试）",
            8: "存储奇偶校验错",
            0x0A: "网关路径不可用",
            0x0B: "网关目标设备无响应",
        }
        base_fc = fc & 0x7F
        fcname = {
            0x01: "读线圈", 0x02: "读离散输入", 0x03: "读保持寄存器",
            0x04: "读输入寄存器", 0x05: "写单线圈", 0x06: "写单寄存器",
            0x0F: "写多线圈", 0x10: "写多寄存器",
        }.get(base_fc, "未知功能码")
        desc = "从站%d  ★异常响应  0x%02X(%s) → 异常码 0x%02X %s" % (
            addr, base_fc, fcname, code, names.get(code, "（未知异常码）"))
        return desc, detail

    if fc in (0x03, 0x04):
        n = len(frame)
        # 请求 8 字节；响应 3+bc+2
        if n == 8:
            a = (frame[2] << 8) | frame[3]
            q = (frame[4] << 8) | frame[5]
            desc = "从站%d  读%s 0x%04X~0x%04X（%d 字，%s）" % (
                addr, "输入寄存器" if fc == 0x04 else "保持寄存器",
                a, a + q - 1, q, area_of(a))
            if q > 125:
                detail.append("★单帧超过 125 字上限（点表规定 ≤125），真主板会拒")
            return desc, detail
        bc = frame[2]
        qty = bc // 2
        desc = "从站%d  读响应 %d 字节 / %d 字%s" % (
            addr, bc, qty, "" if bc % 2 == 0 else " ★字节数为奇数，不合规")
        # 响应本身不带起始地址，只能靠"这一帧之前在问什么"对上。
        vals = [(frame[3 + k * 2] << 8) | frame[4 + k * 2] for k in range(min(qty, 125))]
        if vals:
            if base is not None:
                # 给了 --base 就逐行配字段名，接真机排障时最有用的一段
                for k, v in enumerate(vals):
                    a = base + k
                    detail.append("0x%04X %-22s = %d" % (a, field(a), v))
            else:
                detail.append("值: " + " ".join(str(v) for v in vals[:16])
                              + (" …（共 %d 个）" % len(vals) if len(vals) > 16 else ""))
                detail.append("（不知道起始地址，字段名没配 —— 加 --base 0x0100 可配）")
        return desc, detail

    if fc in (0x05, 0x06):
        a = (frame[2] << 8) | frame[3]
        v = (frame[4] << 8) | frame[5]
        if fc == 0x05:
            if v not in (0xFF00, 0x0000):
                desc = "从站%d  写线圈 %d = 0x%04X  ★非法值（只能是 FF00 或 0000）" % (addr, a, v)
            else:
                desc = "从站%d  写线圈 %d(%s) = %s" % (
                    addr, a, coil_name(a), "ON" if v == 0xFF00 else "OFF")
            return desc, detail
        desc = "从站%d  写寄存器 0x%04X(%s) = %d (0x%04X)  [%s]" % (
            addr, a, field(a), v, v, area_of(a))
        return desc, detail

    if fc in (0x01, 0x02):
        if len(frame) == 8:
            a = (frame[2] << 8) | frame[3]
            q = (frame[4] << 8) | frame[5]
            return "从站%d  读%s %d~%d（%d 个）" % (
                addr, "离散输入" if fc == 0x02 else "线圈", a, a + q - 1, q), detail
        bc = frame[2]
        bits = frame[3:3 + bc]
        on = []
        for bi, byte in enumerate(bits):
            for k in range(8):
                if byte >> k & 1:
                    on.append(bi * 8 + k)
        return "从站%d  位响应 %d 字节，置位: %s" % (
            addr, bc, ",".join(str(x) for x in on) if on else "（全 0）"), detail

    if fc == 0x10:
        if len(frame) >= 9 and (len(frame) - 9) % 2 == 0 and len(frame) != 8:
            a = (frame[2] << 8) | frame[3]
            q = (frame[4] << 8) | frame[5]
            desc = "从站%d  写多寄存器 0x%04X 起 %d 个  ★点表禁用 0x10" % (addr, a, q)
            return desc, detail
        a = (frame[2] << 8) | frame[3]
        q = (frame[4] << 8) | frame[5]
        return "从站%d  写多寄存器响应 0x%04X 起 %d 个" % (addr, a, q), detail

    if fc == 0x0F:
        a = (frame[2] << 8) | frame[3]
        q = (frame[4] << 8) | frame[5]
        return "从站%d  写多线圈 0x%04X 起 %d 个  ★点表禁用 0x0F" % (addr, a, q), detail

    return "从站%d  未知功能码 0x%02X（%d 字节）" % (addr, fc, len(frame)), detail


# ============================================================ 输入解析
HEX_RE = re.compile(r"[0-9A-Fa-f]{2}")
DIR_RE = re.compile(r"^\s*(?:\[[^\]]*\]\s*)?(TX|RX|>>>|<<<|>>|<<|→|<-|-->|<--)\s*[:：]?", re.I)


def bytes_from_line(line):
    """从一行文本里抽出字节。支持 "01 03 ..."、"0x01,0x03"、"01030000"、带 TX/RX 与时间戳的日志行。

    返回 (bytes, direction 或 None)。
    """
    d = None
    m = DIR_RE.match(line)
    if m:
        tok = m.group(1).upper()
        d = "req" if tok in ("TX", ">>>", ">>", "→", "-->") else "resp"
        line = line[m.end():]
    # 去掉常见干扰：注释、方括号时间戳
    line = re.sub(r"[#;].*$", "", line)
    line = re.sub(r"\[[^\]]*\]", " ", line)
    # 连续 hex（01030000 0045...）先按 2 位切
    tokens = re.findall(r"[0-9A-Fa-f]{2,}", line)
    out = bytearray()
    for t in tokens:
        if len(t) % 2:
            continue                                  # 奇数长度：不是 hex 串，跳过
        for k in range(0, len(t), 2):
            out.append(int(t[k:k + 2], 16))
    return bytes(out), d


def is_read_req(frame):
    """8 字节、fc=0x03/0x04 → 是一笔读请求（请求里带起始地址+数量）。"""
    return len(frame) == 8 and frame[1] in (0x03, 0x04)


def read_resp_qty(frame):
    """读响应 → 字数；不是读响应则 None。"""
    if len(frame) >= 5 and frame[1] in (0x03, 0x04) and frame[2] % 2 == 0:
        return frame[2] // 2
    return None


def decode_buffer(buf, label="", show_junk=True, base=None, pending=None):
    """解码一段字节并打印。返回 (总帧数, 坏帧数, 垃圾字节数)。

    pending：未应答的读请求队列 [(起始地址, 字数)]，**会被就地修改**。
      RTU 的读响应**不带起始地址**（协议就是这样），所以一份日志里的响应
      到底属于哪笔请求，只能靠"长度对得上 + 先来先走"推断。
      ★ 这一步不是为了好看，而是能直接看出**响应与请求错配**：
        如果某个响应只能匹配到队首之后的某一笔，说明中间那几笔没回、
        这条响应是迟到的旧帧 —— 也就是 RTU 主站必须做事务校验的原因
        （见联调记录里那个"迟到帧串区"的 bug）。
    """
    frames, junk = split_frames(buf)
    n_bad = 0
    if pending is None:
        pending = []

    # 帧与垃圾按 offset 合成一条时间线输出。
    # ★ 早先分两轮打印（先所有帧、再所有垃圾），offset 是乱的，
    #   排障时看不出"这 3 个垃圾字节夹在哪两帧中间"——而那恰恰是关键信息。
    events = [(off, "frame", fr, ok, note) for off, fr, ok, note in frames]
    if junk:
        runs, start, prev = [], junk[0], junk[0]
        for x in junk[1:]:
            if x == prev + 1:
                prev = x
            else:
                runs.append((start, prev))
                start = prev = x
        runs.append((start, prev))
        events += [(a, "junk", buf[a:b + 1], False, "") for a, b in runs]
    events.sort(key=lambda e: e[0])

    for off, kind, data, ok, note in events:
        if kind == "frame":
            warn = ""
            b = base
            if is_read_req(data):
                pending.append(((data[2] << 8) | data[3], (data[4] << 8) | data[5]))
            else:
                q = read_resp_qty(data)
                if q is not None and pending:
                    hit = next((k for k, (_, pq) in enumerate(pending) if pq == q), None)
                    if hit is None:
                        warn = ("★响应 %d 字与任何在途请求都不符 —— "
                                "要么长度算错，要么这帧不该出现在这儿" % q)
                    else:
                        if hit > 0:
                            warn = ("★匹配到队列里第 %d 笔（中间 %d 笔未应答）→ "
                                    "响应顺序错乱 / 迟到帧" % (hit + 1, hit))
                        if base is None:
                            b = pending[hit][0]
                        del pending[hit]

            desc, detail = fmt_frame(data, b)
            if not ok:
                n_bad += 1
            print("  [%04d] %-45s CRC%s %s" % (
                off, data.hex(" ").upper(), "✓" if ok else "✗", desc))
            if not ok:
                print("         %s" % note)
            if warn:
                print("         %s" % warn)
            for d in detail:
                print("         %s" % d)
            # 帧尾是否紧接另一帧（粘帧）：RTU 要求帧间 ≥3.5 字符静默
            if off + len(data) < len(buf) and try_frame(buf, off + len(data)):
                print("         ⚠ 与下一帧之间没有静默间隔（粘帧）—— 真 485 上会切不开")
        else:
            head = data[:14].hex(" ").upper() + (" …" if len(data) > 14 else "")
            print("  [%04d] %-45s     ✗ 无法成帧 %d 字节" % (off, head, len(data)))
            if show_junk and len(data) >= 3:
                print("         提示: 若这是某帧的前半段，可能是响应被截断"
                      "（120Ω 终端缺失 / 线太长 / 波特率不符）")
    return len(frames), n_bad, len(junk)


# ============================================================ 串口被动监听
# termios 的速率常量不能直接传数字，必须用模块里的 Bxxxx 常量。
BAUD = {}


def _init_baud():
    try:
        import termios
    except ImportError:
        return
    for n in (1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400):
        v = getattr(termios, "B%d" % n, None)
        if v is not None:
            BAUD[n] = v


_init_baud()


def watch_serial(spec, seconds, quiet_gap, base=None):
    """被动监听串口，按到达时间静默切帧（这才看得到真实的帧间隔）。"""
    try:
        import termios
    except ImportError:
        print("[ERR] 本平台不支持 termios（Windows 请改用 --file / --hex）", file=sys.stderr)
        return 1

    path, _, baud = spec.partition("@")
    baud = int(baud or 115200)
    speed = BAUD.get(baud)
    if speed is None:
        print("[ERR] 不支持的波特率: %d" % baud, file=sys.stderr)
        return 1

    fd = os.open(path, os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0                                             # iflag
    attrs[1] = 0                                             # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL  # cflag: 8N1, 忽略 modem 线
    attrs[3] = 0                                             # lflag
    attrs[4] = attrs[5] = speed
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    termios.tcflush(fd, termios.TCIOFLUSH)

    print("[监听] %s @%d 8N1，静默阈值 %.0f ms，最多 %s 秒（Ctrl-C 结束）"
          % (path, baud, quiet_gap * 1000, seconds or "不限"))
    buf = bytearray()
    t_last = time.time()
    t0 = time.time()
    n_frame = n_bad = 0
    try:
        while True:
            if seconds and time.time() - t0 > seconds:
                break
            chunk = os.read(fd, 4096)
            now = time.time()
            if chunk:
                buf += chunk
                t_last = now
                continue
            # 静默超过阈值 → 认为一段结束，解码
            if buf and now - t_last >= quiet_gap:
                print("\n--- 一段 %d 字节 ---" % len(buf))
                f, b, _ = decode_buffer(bytes(buf), show_junk=False, base=base)
                n_frame += f
                n_bad += b
                buf.clear()
            time.sleep(0.002)
    except KeyboardInterrupt:
        pass
    finally:
        if buf:
            print("\n--- 末段 %d 字节（可能是半帧）---" % len(buf))
            decode_buffer(bytes(buf), show_junk=False, base=base)
        os.close(fd)
    print("\n[统计] 共解出 %d 帧，其中 CRC 错 %d 帧" % (n_frame, n_bad))
    return 0


# ============================================================ main
def main():
    ap = argparse.ArgumentParser(
        description="Modbus RTU 帧级解码器（把字节变人话）",
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--hex", help="一段 hex，如 \"01 03 00 00 00 30 45 C0\"")
    ap.add_argument("--file", help="文件，逐行 hex（可带 TX/RX 前缀与时间戳）")
    ap.add_argument("--stdin", action="store_true", help="从标准输入读 hex 文本")
    ap.add_argument("--serial", help="被动监听串口，如 /dev/ttyS1@115200")
    ap.add_argument("--seconds", type=int, default=0, help="监听时长（0=不限）")
    ap.add_argument("--gap", type=float, default=0.005,
                    help="静默切帧阈值，秒（默认 0.005 = 5 ms，与屏侧主站一致）")
    ap.add_argument("--base", default=None,
                    help="这批读响应对应的起始地址，如 0x0100（配了才能显示字段名）")
    args = ap.parse_args()

    base = int(args.base, 0) if args.base else None

    if args.serial:
        return watch_serial(args.serial, args.seconds, args.gap, base)

    if args.hex:
        buf, _ = bytes_from_line(args.hex)
        if not buf:
            print("[ERR] --hex 里没解析出字节", file=sys.stderr)
            return 1
        print("[输入] %d 字节" % len(buf))
        n, bad, junk = decode_buffer(buf, base=base)
        print("\n[统计] %d 帧，CRC 错 %d 帧，解不开 %d 字节" % (n, bad, junk))
        return 0 if (bad == 0 and junk == 0) else 1

    lines = []
    if args.file:
        with open(args.file, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    elif args.stdin or not sys.stdin.isatty():
        lines = sys.stdin.read().splitlines()
    else:
        ap.print_help()
        return 0

    total_f = total_bad = total_junk = 0
    # 跨行共享的"未应答请求队列"：一份联调日志里 TX/RX 是分开的行，
    # 配对必须跨行做，否则每行都重新开始、配不上。
    pending = []
    for ln, line in enumerate(lines, 1):
        buf, d = bytes_from_line(line)
        if not buf:
            continue
        tag = {"req": "TX", "resp": "RX", None: "--"}[d]
        print("\n第 %d 行  %s  (%d 字节)" % (ln, tag, len(buf)))
        n, bad, junk = decode_buffer(buf, base=base, pending=pending)
        total_f += n
        total_bad += bad
        total_junk += junk
    if pending:
        print("\n[未配对] 有 %d 笔读请求没等到响应（超时 / 丢帧）:" % len(pending))
        for a, q in pending:
            print("         0x%04X 起 %d 字" % (a, q))
    print("\n" + "=" * 70)
    print("[统计] 共 %d 帧，CRC 错 %d 帧，解不开 %d 字节" % (total_f, total_bad, total_junk))
    if not HAVE_PT:
        print("[注意] 没导入到点表，字段名显示为 '-'（是不是不在 04_部署 目录下跑？）")
    return 0 if (total_bad == 0 and total_junk == 0) else 1


if __name__ == "__main__":
    sys.exit(main())
