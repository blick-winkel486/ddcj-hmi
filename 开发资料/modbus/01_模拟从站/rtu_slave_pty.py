#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LCD_485 通道 · Modbus RTU 模拟从站（虚拟串口版，不需要 485 硬件）
=================================================================
主站（Qt 界面）走 **真 RTU 帧**，物理层用 Linux pty 虚拟串口对代替，
这样在笔记本上就能把「CRC 低字节在前 / 3.5 字符切帧 / 异常码 / 超时」
全部跑一遍，不必等板子和 485 收发器。

寄存器表、故障注入、动态刷新全部复用 modbus_slave_sim.py —— 一份真值，两个通道，
避免 TCP 能过、RTU 却因为寄存器口径不同而假通过。

用法:
    python3 rtu_slave_pty.py                 # 打印 pty slave 路径，写到 _rtu_port.txt
    python3 rtu_slave_pty.py --unit 1
    # 另开一个终端，主站侧（WSL）:
    DDCJ_MODBUS=rtu:$(cat _rtu_port.txt)@115200 ./ddcj_terminal

    python3 rtu_slave_pty.py --quiet         # 不打印逐帧日志
    python3 rtu_slave_pty.py --fault w_exc03 # 启动即注入（写专属故障，读照旧）

运行中改 _fault.txt 即可热切换故障（300ms 生效），与 TCP 版一致。
控制台命令: fault <模式> / stats / verbose / quit

★ 与 TCP 版的三个不同（也是 RTU 真机上会咬人的地方）:
  1. 帧边界只能靠总线静默 3.5 字符 —— 没有 MBAP 的 length 字段可依；
  2. CRC 校验低字节在前，写反了从站一律静默丢帧，主站只看到"超时"；
  3. pty 不支持 ioctl(TIOCSRS485)，主站侧会退化成 tcdrain 后手动翻向 ——
     这是预期行为，不代表代码有问题；真串口上该 ioctl 生效即自动翻向。
"""

import argparse
import os
import select
import sys
import threading
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import modbus_slave_sim as sim          # noqa: E402  复用寄存器表与故障注入

UNIT_ID = 1
QUIET = {"on": False}
PORT_FILE = os.path.join(HERE, "_rtu_port.txt")

GAP_S = 0.005        # 3.5 字符静默。115200 下理论 0.3ms，用户态取 5ms 保守值，
                     # 与主站侧 ModbusRtuTransport::m_gapMs 保持一致。


def log(msg):
    if not QUIET["on"]:
        print(msg, flush=True)


def crc16(data):
    """标准 Modbus CRC16：多项式 0xA001，初值 0xFFFF。注意上线时低字节在前。"""
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc


def frame_with_crc(addr, pdu):
    body = bytes([addr]) + pdu
    c = crc16(body)
    return body + bytes([c & 0xFF, (c >> 8) & 0xFF])     # ★ 低字节在前


def split_frames(buf):
    """从一段字节流里切出 RTU 帧（可能粘帧）。返回 (帧列表, 剩余无法解析的字节)。"""
    frames, pos = [], 0
    while pos + 4 <= len(buf):
        fc = buf[pos + 1]
        if fc & 0x80:
            exp = 5
        elif fc == 0x03:
            exp = 3 + buf[pos + 2] + 2
        elif fc in (0x05, 0x06):
            exp = 8
        else:
            exp = -1
        cand = []
        if exp > 0 and pos + exp <= len(buf):
            cand.append(exp)
        cand += [L for L in range(4, min(len(buf) - pos, 256) + 1) if L not in cand]
        got = None
        for L in cand:
            body = buf[pos:pos + L - 2]
            if crc16(body) == (buf[pos + L - 2] | (buf[pos + L - 1] << 8)):
                got = L
                break
        if got is None:
            break
        frames.append(buf[pos:pos + got])
        pos += got
    return frames, buf[pos:]


def respond(master_fd, frame):
    """处理一帧请求。frame 含 addr 与 CRC。"""
    addr = frame[0]
    pdu = frame[1:-2]
    if not pdu:
        return
    if addr != UNIT_ID:
        log("[SKIP] addr=%d != %d，不响应（真从站也不回）" % (addr, UNIT_ID))
        return

    fc = pdu[0]
    is_write = fc in (0x05, 0x06)
    mode = sim.FAULT["mode"]
    # 写专属故障（w_ 前缀）：只掐写、读照旧 —— 否则主站判"通信中断"后按钮被锁死，
    # "拒写/下发失败"这条分支永远测不到。
    if mode.startswith("w_") and not is_write:
        mode = "none"

    plan = sim.plan_frame(pdu, mode)
    if plan["delay"]:
        time.sleep(plan["delay"])
        log("[FAULT] %s -> %s" % (mode, plan["note"]))
    act = plan["action"]
    if act == "drop":
        what = "不回包（虚拟链路无法真断，等价超时）" if mode in ("close", "w_close") else plan["note"]
        log("[FAULT] %s -> %s fc=0x%02X" % (mode, what, fc))
        return
    if act == "garbage":
        import random as _r
        junk = bytes(_r.randrange(256) for _ in range(_r.choice([8, 12, 20])))
        log("[FAULT] %s -> %s %s" % (mode, plan["note"], junk.hex(" ")))
        os.write(master_fd, junk)
        return

    if act == "exc":
        resp = bytes([(fc | 0x80) & 0xFF, plan["exc_code"]])
        log("[FAULT] %s -> 异常码 0x%02X" % (mode, plan["exc_code"]))
    else:
        req = pdu
        if mode == "clamp":
            req, ov, nv = sim.clamp_pdu(pdu)
            if ov is not None and ov != nv:
                a = (pdu[1] << 8) | pdu[2]
                log("[FAULT] clamp -> 0x%04X 写的 %d 被夹成 %d（主站回显的是夹紧值）"
                    % (a, ov, nv))
        resp = sim.handle_pdu(req)

    # ---- 物理层劣化：直接在落线字节上动手脚 ----
    out = frame_with_crc(addr, resp)
    if act == "truncate":
        n = plan["trunc_n"] or max(2, len(out) // 2)
        log("[FAULT] %s -> 只发 %d/%d 字节（模拟波形塌陷）" % (mode, n, len(out)))
        os.write(master_fd, out[:n])
        return
    if act == "badcrc":
        # 把 CRC 两个字节交换：内容明明对，校验就是过不了。
        # 主站若"收到就信"，这条会直接把错值写进界面，而且没人发现。
        out = out[:-2] + bytes([out[-1], out[-2]])
        log("[FAULT] %s -> CRC 字节序写反 %s" % (mode, out.hex(" ")))
        os.write(master_fd, out)
        return
    if act == "sticky":
        # 连写两遍、中间不留静默：主站按 3.5 字符切帧时会把两帧当成一帧。
        # 验的是主站有没有"按 CRC 逐长度兜底重切"的能力。
        log("[FAULT] %s -> 同一帧连发两遍（无静默间隔）" % mode)
        os.write(master_fd, out + out)
        return

    os.write(master_fd, out)
    if act == "normal" and not resp[0] & 0x80:
        if fc == 0x03:
            a = (pdu[1] << 8) | pdu[2]
            q = (pdu[3] << 8) | pdu[4]
            if sim.VERBOSE["on"]:
                log("[RD ] fc=03 addr=0x%04X qty=%d -> %d B" % (a, q, len(resp)))
        elif fc == 0x06:
            log("[WR ] fc=06 addr=0x%04X = %d" % ((pdu[1] << 8) | pdu[2], (pdu[3] << 8) | pdu[4]))
        elif fc == 0x05:
            log("[COIL] fc=05 coil=%d = %d" % ((pdu[1] << 8) | pdu[2],
                                              1 if ((pdu[3] << 8) | pdu[4]) == 0xFF00 else 0))


def console_thread():
    for line in sys.stdin:
        cmd = line.strip().split()
        if not cmd:
            continue
        op = cmd[0].lower()
        if op == "quit":
            sim.RUNNING["on"] = False
            break
        elif op == "fault" and len(cmd) >= 2:
            sim.FAULT["mode"] = cmd[1]
            log("[CTRL] 故障模式 = %s" % cmd[1])
        elif op == "verbose":
            sim.VERBOSE["on"] = not sim.VERBOSE["on"]
            log("[CTRL] 逐帧日志 = %s" % ("开" if sim.VERBOSE["on"] else "关"))
        elif op == "stats":
            print("[STATS] req=%d err=%d badcrc=%d"
                  % (sim.STATS["req"], sim.STATS["err"], STATS["badcrc"]), flush=True)
        elif op == "help":
            print("命令: fault <模式> | verbose | stats | quit", flush=True)
            print("  模式（与 TCP 版同一张表，另加 RTU 专属的物理层劣化）:", flush=True)
            for k in sim.FAULT_INFO:
                print("    %-13s %s" % (k, sim.FAULT_INFO[k]), flush=True)
            print("    以上均可加 w_ 前缀 = 只对写请求生效", flush=True)
        else:
            print("未知命令，输入 help", flush=True)


STATS = {"badcrc": 0}


def main():
    global UNIT_ID
    ap = argparse.ArgumentParser()
    ap.add_argument("--unit", type=int, default=1)
    ap.add_argument("--fault", default="none", choices=sorted(sim.ALL_MODES))
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--port-file", default=PORT_FILE)
    ap.add_argument("--fault-file", default=os.path.join(HERE, "_fault.txt"))
    args = ap.parse_args()

    UNIT_ID = args.unit
    sim.UNIT_ID = args.unit
    sim.FAULT["mode"] = args.fault
    QUIET["on"] = args.quiet
    sim.QUIET["on"] = args.quiet

    sim.init_registers()
    sim.refresh()

    master_fd, slave_fd = os.openpty()
    slave_name = os.ttyname(slave_fd)
    # pty 默认带行规程：会把 0x0A 转成 CRLF、还会回显。RTU 是二进制，
    # 必须先把从设备设成 raw（主站 open 时也会 cfmakeraw，这里抢在前面以防万一）。
    try:
        tty.setraw(slave_fd)
    except Exception as ex:                      # noqa: BLE001
        log("[WARN] setraw 失败: %s" % ex)

    try:
        with open(args.port_file, "w", encoding="utf-8") as f:
            f.write(slave_name)
    except OSError as ex:
        log("[WARN] 写端口文件失败: %s" % ex)

    print("=" * 62)
    print(" LCD_485 Modbus RTU 模拟从站（虚拟串口）")
    print(" 虚拟串口: %s   unit=%d   功能码 0x03/0x06/0x05" % (slave_name, UNIT_ID))
    print(" 主站侧:   DDCJ_MODBUS=rtu:%s@115200" % slave_name)
    print(" 故障模式: %s   控制台输入 help" % sim.FAULT["mode"])
    print("=" * 62, flush=True)

    threading.Thread(target=console_thread, daemon=True).start()
    threading.Thread(target=sim.fault_file_thread, args=(args.fault_file,), daemon=True).start()

    buf = b""
    last_rx = 0.0
    last_tick = 0.0
    try:
        while sim.RUNNING["on"]:
            try:
                r, _, _ = select.select([master_fd], [], [], 0.002)
            except InterruptedError:
                continue
            now = time.time()
            if r:
                try:
                    chunk = os.read(master_fd, 512)
                except OSError as ex:
                    log("[ERR] 读虚拟串口失败: %s" % ex)
                    break
                if chunk:
                    buf += chunk
                    last_rx = now
                if len(buf) > 4096:
                    STATS["badcrc"] += 1
                    log("[ERR] 接收缓冲溢出，清空（主站波特率/校验对不上？）")
                    buf = b""
            # 静默 3.5 字符 = 一帧结束
            if buf and (now - last_rx) >= GAP_S:
                frames, rest = split_frames(buf)
                if not frames and rest:
                    STATS["badcrc"] += 1
                    log("[ERR] CRC 不匹配，丢弃 %s" % rest.hex(" "))
                    buf = b""
                else:
                    buf = rest
                    for fr in frames:
                        respond(master_fd, fr)
            # 动态量每秒刷新一次（体温、时钟等），与 TCP 版同频
            if now - last_tick >= 1.0:
                sim.refresh()
                last_tick = now
    except KeyboardInterrupt:
        print("\n[EXIT] Ctrl+C", flush=True)
    finally:
        os.close(master_fd)
        os.close(slave_fd)
        try:
            os.unlink(args.port_file)
        except OSError:
            pass


if __name__ == "__main__":
    main()
