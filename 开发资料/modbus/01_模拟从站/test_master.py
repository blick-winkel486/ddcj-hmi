#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
模拟从站自检客户端（主站侧最小实现，零依赖）
=============================================
验 6 件事：
  1. 0x03 读信息区 0x0100 起 48 字
  2. 0x03 读事件区 161 字 —— 必须分两帧（125 + 36），验证边界
  3. 0x06 写单寄存器（0x0107）并能读回
  4. 0x06 写 0x003B（FLASH_INIT）→ 期望异常 0x03
  5. 0x05 写线圈 13 → 读 0x0104 应随之变化
  6. 非法地址 → 0x02；不支持功能码 0x04 → 0x01

用法: python test_master.py [--host 127.0.0.1] [--port 5020] [--unit 1]
"""

import argparse
import socket
import struct
import sys


class MinimalMaster:
    def __init__(self, host, port, unit=1, timeout=1.5):
        self.host, self.port, self.unit, self.timeout = host, port, unit, timeout
        self.tid = 0

    def _txn(self, pdu):
        self.tid = (self.tid + 1) & 0xFFFF
        s = socket.create_connection((self.host, self.port), timeout=self.timeout)
        try:
            s.sendall(struct.pack(">HHHB", self.tid, 0, len(pdu) + 1, self.unit) + pdu)
            head = self._recv(s, 7)
            if head is None:
                raise TimeoutError("no response")
            tid, pid, length, unit = struct.unpack(">HHHB", head)
            body = self._recv(s, length - 1)
            if tid != self.tid:
                raise ValueError("transaction id mismatch")
            return body
        finally:
            s.close()

    @staticmethod
    def _recv(sock, n):
        buf = b""
        while len(buf) < n:
            c = sock.recv(n - len(buf))
            if not c:
                return None if not buf else buf
            buf += c
        return buf

    def read_holding(self, addr, qty):
        r = self._txn(struct.pack(">BHH", 0x03, addr, qty))
        if r[0] & 0x80:
            raise RuntimeError("exception 0x%02X" % r[1])
        return list(struct.unpack(">" + "H" * qty, r[2:2 + qty * 2]))

    def write_reg(self, addr, val):
        r = self._txn(struct.pack(">BHH", 0x06, addr, val))
        if r[0] & 0x80:
            raise RuntimeError("exception 0x%02X" % r[1])
        return True

    def write_coil(self, coil, on):
        r = self._txn(struct.pack(">BHH", 0x05, coil, 0xFF00 if on else 0x0000))
        if r[0] & 0x80:
            raise RuntimeError("exception 0x%02X" % r[1])
        return True

    def raw(self, pdu):
        """返回 PDU，异常码不抛，交给调用方判断。"""
        return self._txn(pdu)


PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(("  [PASS] " if cond else "  [FAIL] ") + name + (("  " + detail) if detail else ""))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5020)
    ap.add_argument("--unit", type=int, default=1)
    a = ap.parse_args()
    m = MinimalMaster(a.host, a.port, a.unit)

    print("\n== 1) 读信息区 0x0100 起 48 字 ==")
    regs = m.read_holding(0x0100, 48)
    sw1 = regs[0x0100 - 0x0100]
    t1 = struct.unpack("h", struct.pack("H", regs[0x0107 - 0x0100]))[0]
    check("返回 48 字", len(regs) == 48)
    check("0x0100 开入位含合位/工作位置/已储能", (sw1 & 0x29) == 0x29, "sw1=0x%04X" % sw1)
    check("0x0107 温度在合理区间", 150 <= t1 <= 450, "t1=%d (=%.1fC)" % (t1, t1 / 10.0))

    print("\n== 2) 事件区 161 字必须分两帧 ==")
    f1 = m.read_holding(0x0200, 125)
    f2 = m.read_holding(0x027D, 36)
    check("第一帧 125 字", len(f1) == 125)
    check("第二帧 36 字", len(f2) == 36)
    check("末字 = 有效条数", f2[-1] == 3, "count=%d" % f2[-1])

    print("\n== 3) 0x06 写单寄存器并读回 ==")
    before = m.read_holding(0x0107, 1)[0]
    m.write_reg(0x0002, 550)                    # 改无线告警门限 → 只读区之外可写
    after = m.read_holding(0x0002, 1)[0]
    check("写 0x0002 = 550 成功读回", after == 550, "before_th=%d after=%d" % (before, after))
    m.write_reg(0x0002, 600)                    # 还原

    print("\n== 4) 写 FLASH_INIT 0x003B → 期望异常 0x86/0x03 ==")
    r = m.raw(struct.pack(">BHH", 0x06, 0x003B, 1))
    check("回异常 0x86/0x03", r[0] == 0x86 and r[1] == 0x03, "resp=%s" % r.hex())

    print("\n== 5) 0x05 写线圈 13 → 0x0104 应变化 ==")
    m.write_coil(13, True)
    ls1 = m.read_holding(0x0104, 1)[0]
    m.write_coil(13, False)
    ls2 = m.read_holding(0x0104, 1)[0]
    check("挂牌时 0x0104=0（停电/禁止）", ls1 == 0, "ls=%d" % ls1)
    check("摘牌时 0x0104=1（送电）", ls2 == 1, "ls=%d" % ls2)

    print("\n== 6) 异常路径 ==")
    r = m.raw(struct.pack(">BHH", 0x03, 0x0500, 10))
    check("非法地址回 0x83/0x02", r[0] == 0x83 and r[1] == 0x02, "resp=%s" % r.hex())
    r = m.raw(struct.pack(">BHH", 0x04, 0x0100, 1))
    check("不支持功能码回 0x84/0x01", r[0] == 0x84 and r[1] == 0x01, "resp=%s" % r.hex())
    r = m.raw(struct.pack(">BHH", 0x03, 0x0100, 200))
    check("超 125 字回 0x83/0x02", r[0] == 0x83 and r[1] == 0x02, "resp=%s" % r.hex())

    print("\n---- 小结 ----")
    print("PASS %d / FAIL %d" % (len(PASS), len(FAIL)))
    for f in FAIL:
        print("  未通过: " + f)
    sys.exit(0 if not FAIL else 1)


if __name__ == "__main__":
    main()
