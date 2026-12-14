#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
点表全量验收（对着真主板跑一遍，出验收报告）
=============================================
主板到手第一件事不是点界面，是**先把点表验一遍** —— 因为现场最常见的故障
不是"接头松了"，而是**点表版本不一致**：主板固件里 0x0038 是背光、
我们以为它是别的；或者某个地址根本没实现，读回来恒 0。

界面上一页页点、拿眼睛比对，既慢又漏。这个脚本一条命令扫完：

    A 读可达性      配置区 60 字 / 信息区 51 字 / 事件区 161 字(2 帧) / 操作区 141 字
    B 越界保护      越界地址必须回 0x02，只读区写必须回 0x03
    C 写保护        0x003B FLASH_INIT 必须拒写
    D 实况快照      配置区逐项对照点表默认值 + 信息区关键项 + 主板时钟
    D4 屏侧轮询     读 modbus_manager.cpp 源码，确认轮询长度覆盖到点表最后一个字段
    E 写入回读      （需 --write）写测试值 → 回读 → 写回原值
    F 线圈          （需 --write）写线圈 → 靠状态位间接回读

★ 安全：默认**只读**。写入测试要显式 --write，且：
    · 通信参数（0x0000 模块地址 / 0x0001 波特率）**永远不测** —— 写错了屏就再也连不上；
    · 命令类（清记录 / 复位 / 语音 / 控制界面）不测 —— 有副作用；
    · 每个可写项写完立刻写回原值，并回读确认已还原；
    · 高风险线圈（11 验电 / 13 禁止合闸 / 14 挂牌）要 --unsafe-coils 才测。

用法:
    # 对模拟从站（先起 01_模拟从站/modbus_slave_sim.py）
    python3 verify_point_table.py --host 127.0.0.1 --port 5020

    # 对真主板（RTU，LCD_485）
    python3 verify_point_table.py --rtu /dev/ttyS1@115200

    # 加写入回读 + 导出报告
    python3 verify_point_table.py --host 192.168.137.209 --port 5020 --write --csv report.csv

退出码 0 = 无 FAIL，1 = 有 FAIL。

⚠ 本脚本里的点表是**独立抄自 `02_寄存器映射/寄存器映射表.md` 的第二份口径**，
   故意不从代码生成 —— 只有两份独立口径才能互相验证。
   点表改了口径，这里要同步改，否则验收结论是假的。
"""

import argparse
import csv
import os
import re
import select
import socket
import struct
import sys
import time

UNIT = 1
TIMEOUT = 0.6

# 仓库根（本脚本在 开发资料/modbus/04_部署/ 下，往上三级）
REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))

# ============================================================ 点表（独立口径）
# 字段: addr, name, kind, default, rng, rw, note
#   kind: u16 / s16 / bits / enum / time / ver / wo(只写命令) / na(未定义)
#   rw  : rw 读写 / ro 只读 / wo 只写 / no 禁止写
CFG_SPEC = [
    (0x0000, "MODULE_ADDR",   "u16",  1,    (1, 247),   "rw", "★通信参数，验收永不写"),
    (0x0001, "BAUD_RATE",     "enum", 9600, None,       "rw", "★通信参数，验收永不写"),
    (0x0002, "WIRELESS_ALM",  "u16",  600,  None,       "rw", "无线测温告警 ÷10℃"),
    (0x0003, "ENV_TEMP_ALM",  "u16",  600,  None,       "rw", "环境温度告警 ÷10℃"),
    (0x0004, "ENV_HUM_ALM",   "u16",  900,  None,       "rw", "环境湿度告警 ÷10%RH"),
    (0x0005, "HEAT1_T_START", "u16",  50,   None,       "rw", "加热1 温控启动"),
    (0x0006, "HEAT1_T_STOP",  "u16",  150,  None,       "rw", "加热1 温控停止"),
    (0x0007, "HEAT1_H_START", "u16",  800,  None,       "rw", ""),
    (0x0008, "HEAT1_H_STOP",  "u16",  500,  None,       "rw", ""),
    (0x0009, "HEAT2_T_START", "u16",  50,   None,       "rw", ""),
    (0x000A, "HEAT2_T_STOP",  "u16",  150,  None,       "rw", ""),
    (0x000B, "HEAT2_H_START", "u16",  800,  None,       "rw", ""),
    (0x000C, "HEAT2_H_STOP",  "u16",  500,  None,       "rw", ""),
    (0x000D, "SET_YEAR",      "time", None, None,       "rw", "时间设置，写后同步 DS1302"),
    (0x000E, "SET_MONTH",     "time", None, None,       "rw", ""),
    (0x000F, "SET_DAY",       "time", None, None,       "rw", ""),
    (0x0010, "SET_HOUR",      "time", None, None,       "rw", ""),
    (0x0011, "SET_MINUTE",    "time", None, None,       "rw", ""),
    (0x0012, "SET_SECOND",    "time", None, None,       "rw", ""),
    (0x0013, "SMOKE_ALM",     "u16",  900,  None,       "rw", "ppm"),
    (0x0014, "AA_ALM",        "u16",  30,   None,       "rw", "dBμV"),
    (0x0015, "TEV_ALM",       "u16",  30,   None,       "rw", "dBmV"),
    (0x0016, "UHF_ALM",       "s16",  -30,  None,       "rw", "dBm，有符号"),
    (0x0017, "FIRE_ALM",      "u16",  500,  None,       "rw", "弧光"),
    (0x0018, "MODE_SET",      "bits", 0x0007, None,     "rw", ".0加热1 .1加热2 .2除湿 .3排风；1=自动"),
    (0x0019, "SENSOR2_TYPE",  "enum", 1,    (0, 3),     "rw", "0不用/1弧光/2烟感/3机械"),
    (0x001A, "—",             "na",   None, None,       None, "映射表未定义"),
    (0x001B, "—",             "na",   None, None,       None, "映射表未定义"),
    (0x001C, "EVENT_CLR",     "wo",   None, None,       "wo", "低字节写 0x10 清事件"),
    (0x001D, "DEVICE_RST",    "wo",   None, None,       "wo", "低字节写 0x10 装置复归"),
    (0x001E, "WIRELESS_A1_H", "u16",  None, None,       "rw", "12 点地址配对，共 24 字"),
    (0x0036, "VOICE_CTRL",    "wo",   0,    None,       "wo", "位域，MCU 执行后自动清 0"),
    (0x0037, "CTRL_IF_SW",    "wo",   None, None,       "wo", ".0 进控制界面 / .1 退出"),
    (0x0038, "BACKLIGHT_SET", "u16",  5,    (0, 60),    "rw", "背光延时 min，0=常亮"),
    (0x0039, "ADMIN_CODE",    "u16",  1234, (1, 9999),  "rw", "管理员密码"),
    # ★ dflt 写的是"显示值"不是原始值：ver 类会被格式化成 "V1.1" 再去比，
    #   这里若写 11 就恒不相等 → 一条正常的版本号被报成"与默认不同"（假警告）。
    (0x003A, "SOFT_VER",      "ver",  "V1.1", None,     "ro", "÷10 → V1.1"),
    (0x003B, "FLASH_INIT",    "u16",  None, None,       "no", "★禁止写入，写必回 0x03"),
]

INFO_SPEC = [
    (0x0100, "SW1_STATE",     "bits", "开入直读 .0~.6 + .7 高压带电合成位"),
    (0x0101, "ALARM1",        "bits", ".15故障 .14总告警 .13局放 .12弧光 .10烟感"),
    (0x0102, "ALARM2",        "bits", ".15湿度2 .14温度2 .13湿度1 .12温度1；.0~.11 无线 12 点"),
    (0x0103, "RELAY_STATE",   "bits", ".0~.5 加热1/加热2/排风/除湿/照明/告警 .6闭锁 .7动作"),
    (0x0104, "LISTING_STATE", "enum", "0停电/1送电/2已接地/3禁止合闸/4未知"),
    (0x0105, "EVENT_NUM",     "u16",  "事件条数"),
    (0x0106, "PERIPH_STAT",   "bits", ".1无线 .2温湿度1 .3温湿度2 .4弧光 .5局放 .6烟感 .9触摸 .10语音 .15人体"),
    (0x0107, "TEMP1",         "s16",  "÷10℃"),
    (0x0108, "HUM1",          "u16",  "÷10%RH"),
    (0x0109, "TEMP2",         "s16",  "÷10℃"),
    (0x010A, "HUM2",          "u16",  "÷10%RH"),
    (0x010B, "T_A1",          "s16",  "12 点无线测温 A1,B1,C1,A2,B2,C2,A3,B3,C3,A4,B4,C4"),
    (0x0117, "AA_NUM",        "u16",  "局放超声波：次数"),
    (0x0118, "AA_AMP",        "u16",  "幅值 dBμV"),
    (0x0119, "AA_MEAN",       "u16",  "均值"),
    (0x011A, "AA_ALARM",      "u16",  "告警"),
    (0x011B, "TEV_NUM",       "u16",  "局放地电波：次数"),
    (0x011C, "TEV_AMP",       "u16",  "幅值 dBmV"),
    (0x011D, "TEV_MEAN",      "u16",  "均值"),
    (0x011E, "TEV_ALARM",     "u16",  "告警"),
    (0x011F, "UHF_NUM",       "u16",  "局放特高频：次数"),
    (0x0120, "UHF_AMP",       "s16",  "幅值 dBm"),
    (0x0121, "UHF_MEAN",      "s16",  "均值"),
    (0x0122, "UHF_ALARM",     "u16",  "告警"),
    (0x0123, "FIRE_U",        "u16",  "弧光电压 ÷100 = mW/cm²"),
    (0x0124, "SMOKE_NUM",     "u16",  "ppm"),
    (0x0125, "WT_STATE",      "bits", "12 点在线位 bit0=A1 … bit11=C4"),
    (0x0126, "DATA_FLAG",     "u16",  "数据刷新标志"),
    (0x0127, "DISP_CTRL1",    "u16",  "主板→屏 页面跳转"),
    (0x0128, "DISP_CTRL2",    "u16",  "主板→屏 视频切换"),
    (0x012D, "NOW_YEAR",      "time", "主板时钟：年"),
    (0x012E, "NOW_MONTH",     "time", "月"),
    (0x012F, "NOW_DAY",       "time", "日"),
    (0x0130, "NOW_HOUR",      "time", "时 ★曾是轮询盲区"),
    (0x0131, "NOW_MINUTE",    "time", "分 ★曾是轮询盲区"),
    (0x0132, "NOW_SECOND",    "time", "秒 ★曾是轮询盲区"),
]
# 说明：信息区 0x010B~0x0116 是 12 点无线测温、0x0117~0x0122 是局放三项四项、
# 0x011F 之后的连续段，这里只列**需要人工看一眼**的关键项；其余地址由 A2 整段读取覆盖
# —— 验收的目的不是把 51 个值全打印出来，而是"整段读得回来"且关键项口径对得上。

# 线圈：点表**没有 0x01 读线圈**，只能"写 → 靠状态位间接回读"，所以默认不测
COIL_SPEC = [
    (1,  "加热1",           "低"),
    (2,  "加热2",           "低"),
    (3,  "排风",            "低"),
    (4,  "除湿",            "低"),
    (5,  "照明",            "低"),
    (7,  "装置复归",        "中"),
    (8,  "清除事件记录",    "低"),
    (9,  "清除操作记录",    "低"),
    (11, "带电检测自检",    "高"),
    (13, "禁止合闸 投入/解除", "高"),
    (14, "挂牌/摘牌",       "高"),
]
UNSAFE_COILS = {11, 13, 14}

# 写入测试黑名单：写错会断链 / 有副作用 / 用户要记住的值
NO_WRITE_ADDR = {
    0x0000, 0x0001,      # 通信参数，写错屏就再也连不上
    0x000D, 0x000E, 0x000F, 0x0010, 0x0011, 0x0012,   # 时间设置
    0x001C, 0x001D,      # 清记录 / 复归（命令）
    0x001E,              # 12 点配对 24 字整段，单独测没意义
    0x0036, 0x0037,      # 语音 / 控制界面（命令）
    0x0039,              # 管理员密码，改了要记住
}


# ============================================================ 传输层
class Link:
    """只做 0x03 / 0x06 / 0x05 三种 PDU，够验收用了。"""

    def __init__(self):
        self.sock = None
        self.fd = None
        self.rx = b""
        self.tid = 0
        self.name = ""

    # ---------------- TCP
    def open_tcp(self, host, port):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.settimeout(3)
        s.connect((host, port))
        s.settimeout(TIMEOUT)
        self.sock = s
        self.name = "TCP %s:%d" % (host, port)

    # ---------------- RTU
    def open_rtu(self, dev, baud):
        import tty
        self.fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(self.fd)
        self.name = "RTU %s@%d" % (dev, baud)
        # 波特率交给已有工具设，这里只保证是 raw：
        # （真机验收前请确认 ttyS1 已 termios 到 115200 8N1 —— 板子上跑 HMI 时它已经是了）

    def close(self):
        if self.sock:
            self.sock.close()
            self.sock = None
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

    # ---------------- 帧
    @staticmethod
    def _crc(data):
        crc = 0xFFFF
        for b in data:
            crc ^= b
            for _ in range(8):
                crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
        return crc

    def _send(self, pdu):
        if self.sock:
            self.tid = (self.tid + 1) & 0xFFFF
            mbap = struct.pack(">HHHB", self.tid, 0, len(pdu) + 1, UNIT)
            self.sock.sendall(mbap + pdu)
            return
        body = bytes([UNIT]) + pdu
        c = self._crc(body)
        os.write(self.fd, body + bytes([c & 0xFF, (c >> 8) & 0xFF]))

    def _recv(self):
        """返回完整 PDU（不含 MBAP / 不含 addr 和 CRC）；无响应返回 None。"""
        if self.sock:
            try:
                head = b""
                while len(head) < 7:
                    chunk = self.sock.recv(7 - len(head))
                    if not chunk:
                        return None
                    head += chunk
                tid, _, ln, _ = struct.unpack(">HHHB", head)
                body = b""
                while len(body) < ln - 1:
                    chunk = self.sock.recv(ln - 1 - len(body))
                    if not chunk:
                        return None
                    body += chunk
                return body if tid == self.tid else None
            except (socket.timeout, OSError):
                return None
        # RTU：静默 6ms 判帧尾
        t0 = time.time()
        buf, last = b"", 0.0
        while time.time() - t0 < TIMEOUT:
            r, _, _ = select.select([self.fd], [], [], 0.002)
            if r:
                try:
                    buf += os.read(self.fd, 512)
                except OSError:
                    return None
                last = time.time()
            elif buf and (time.time() - last) >= 0.006:
                break
        if len(buf) < 4:
            return None
        body, crc = buf[:-2], (buf[-2] | (buf[-1] << 8))
        if self._crc(body) != crc or body[0] != UNIT:
            return None
        return body[1:]

    def read(self, addr, qty):
        self._send(struct.pack(">BHH", 0x03, addr, qty))
        pdu = self._recv()
        if not pdu:
            return None, "无响应/超时"
        if pdu[0] & 0x80:
            return None, "异常码 0x%02X" % pdu[1]
        if pdu[0] != 0x03:
            return None, "功能码不符 0x%02X" % pdu[0]
        n = pdu[1]
        if len(pdu) < 2 + n:
            return None, "响应长度不足"
        vals = [struct.unpack(">H", pdu[2 + i * 2:4 + i * 2])[0] for i in range(n // 2)]
        return vals, None

    def write_reg(self, addr, val):
        self._send(struct.pack(">BHH", 0x06, addr, val))
        pdu = self._recv()
        if not pdu:
            return None, "无响应/超时"
        if pdu[0] & 0x80:
            return None, "异常码 0x%02X" % pdu[1]
        if len(pdu) < 5:
            return None, "响应过短"
        return struct.unpack(">HH", pdu[1:5]), None

    def write_coil(self, coil, on):
        self._send(struct.pack(">BHH", 0x05, coil, 0xFF00 if on else 0x0000))
        pdu = self._recv()
        if not pdu:
            return None, "无响应/超时"
        if pdu[0] & 0x80:
            return None, "异常码 0x%02X" % pdu[1]
        return True, None


# ============================================================ 报告
RESULTS = []      # (等级, 编号, 项, 实测, 判定)


def rec(level, tid, item, actual, verdict):
    RESULTS.append((level, tid, item, actual, verdict))
    mark = {"ok": "PASS", "warn": "WARN", "fail": "FAIL", "skip": "SKIP"}[level]
    print("  %-4s %-4s %-34s %-22s %s"
          % (mark, tid, item, str(actual)[:22], verdict), flush=True)


def main():
    ap = argparse.ArgumentParser(description="点表全量验收")
    ap.add_argument("--host", default=None, help="TCP 从站地址")
    ap.add_argument("--port", type=int, default=5020)
    ap.add_argument("--rtu", default=None, help="/dev/ttyS1@115200")
    ap.add_argument("--unit", type=int, default=1)
    ap.add_argument("--write", action="store_true", help="做写入-回读（会临时改变参数，写完即还原）")
    ap.add_argument("--unsafe-coils", action="store_true", help="连高风险线圈(11/13/14)一起测")
    ap.add_argument("--csv", default=None, help="把报告导出成 CSV")
    args = ap.parse_args()

    global UNIT
    UNIT = args.unit

    L = Link()
    try:
        if args.rtu:
            dev, _, baud = args.rtu.partition("@")
            L.open_rtu(dev, int(baud or 115200))
        elif args.host:
            L.open_tcp(args.host, args.port)
        else:
            ap.error("必须给 --host 或 --rtu")
    except Exception as ex:                      # noqa: BLE001
        print("[ERR] 打不开通道: %s" % ex)
        return 1

    print("=" * 78)
    print(" 点表全量验收   通道: %s   unit=%d" % (L.name, UNIT))
    print(" 模式: %s" % ("只读（默认）" if not args.write else "只读 + 写入回读（会临时改参数）"))
    print("=" * 78, flush=True)

    try:
        # ================= A 读可达性 =================
        print("\n【A】读可达性 —— 每一段都要能整段读回来")
        blocks = [
            ("A1", 0x0000, 60,  "配置参数区 0x0000~0x003B"),
            ("A2", 0x0100, 51,  "设备信息区 0x0100~0x0132"),
            ("A3", 0x0200, 125, "事件记录区 第1帧 0x0200~0x027C"),
            ("A4", 0x027D, 36,  "事件记录区 第2帧 0x027D~0x02A0"),
            ("A5", 0x0D00, 125, "操作记录区 第1帧 0x0D00~0x0D7C"),
            ("A6", 0x0D7D, 16,  "操作记录区 第2帧 0x0D7D~0x0D8C"),
        ]
        got = {}
        for tid, addr, qty, name in blocks:
            vals, err = L.read(addr, qty)
            if err:
                rec("fail", tid, name, err, "读不到 —— 点表版本可能不一致")
            else:
                got[(addr, qty)] = vals
                nonz = sum(1 for v in vals if v)
                rec("ok", tid, name, "%d 字(非零 %d)" % (len(vals), nonz), "")

        # ================= B 越界与只读保护 =================
        print("\n【B】边界保护 —— 越界必须 0x02，只读区写必须 0x03")
        for tid, addr, qty, name in [
            ("B1", 0x003C, 1,  "读 0x003C（配置区外）"),
            ("B2", 0x0133, 1,  "读 0x0133（信息区外）"),
            ("B3", 0x9999, 1,  "读 0x9999（完全越界）"),
            ("B4", 0x0200, 300, "读 300 字（超单帧 125）"),
        ]:
            vals, err = L.read(addr, qty)
            if vals is not None:
                rec("fail", tid, name, "被接受了", "主板没做越界检查 —— 现场会读到垃圾")
            elif tid == "B4":
                # 数量超限严格说该回 0x03（非法值），地址越界才回 0x02。
                # 但点表只规定"≤125"，主板怎么回没写死 —— 只要拒了就算合格，
                # 回哪个码记在报告里，接真机时对照 Q3 看。
                rec("ok" if "0x02" in str(err) or "0x03" in str(err) else "warn",
                    tid, name, err, "")
            elif "0x02" in str(err):
                rec("ok", tid, name, err, "")
            else:
                rec("warn", tid, name, err, "不是 0x02（若是 0x03，见 Q3：分不清地址错与值错）")

        # B5 只读区写
        _, err = L.write_reg(0x0100, 1)
        if err and "0x03" in err:
            rec("ok", "B5", "写只读区 0x0100", err, "")
        elif err and "0x02" in err:
            rec("warn", "B5", "写只读区 0x0100", err, "回了 0x02，标准应为 0x03")
        else:
            rec("fail", "B5", "写只读区 0x0100", err or "被接受了", "只读区能写进去")

        # ================= C 写保护 =================
        print("\n【C】写保护 —— FLASH_INIT 写必拒")
        _, err = L.write_reg(0x003B, 1)
        if err and "0x03" in err:
            rec("ok", "C1", "写 0x003B FLASH_INIT", err, "")
        elif err:
            rec("warn", "C1", "写 0x003B FLASH_INIT", err, "拒绝了但不是 0x03")
        else:
            rec("fail", "C1", "写 0x003B FLASH_INIT", "被接受了", "★写保护失效，可能改写 Flash")

        # ================= D 实况快照 =================
        print("\n【D】实测值快照（配置区，对照点表默认值）")
        cfg = got.get((0x0000, 60))
        if cfg:
            for addr, name, kind, dflt, rng, rw, note in CFG_SPEC:
                if addr >= len(cfg):
                    continue
                raw = cfg[addr]
                if kind == "na":
                    rec("skip", "D", "0x%04X 未定义" % addr, raw, "映射表无此项，仅记录")
                    continue
                show = raw - 0x10000 if kind == "s16" and raw > 32767 else raw
                if kind == "ver":
                    show = "V%.1f" % (raw / 10.0)
                ok = True
                why = ""
                if dflt is not None and kind not in ("time", "wo", "na"):
                    # 默认值只作参考：现场改过参数很正常，不一致不算失败。
                    # ★ 比的是 show（已按 s16 解符号），不是 raw ——
                    #   UHF_ALM 默认 -30，raw 是 0xFFE2=65506，拿 raw 比会恒不相等，
                    #   于是一个正常的 -30 被报成"与默认不同"（假警告，踩过）。
                    if show != dflt:
                        why = "与点表默认 %s 不同（现场可能改过）" % dflt
                        ok = False
                if rng and not (rng[0] <= show <= rng[1]):
                    rec("fail", "D", "0x%04X %s" % (addr, name), show,
                        "★超出点表范围 %s~%s" % rng)
                    continue
                rec("ok" if ok else "warn", "D", "0x%04X %s" % (addr, name),
                    show, why)

        info = got.get((0x0100, 51))
        if info:
            print("\n【D2】实测值快照（信息区关键项）")
            for addr, name, kind, note in INFO_SPEC:
                # ★ 注意 info 是"从 0x0100 起"的数组，索引必须减基址。
                #   直接拿绝对地址当索引会全部越界 → 整段静默跳过（写过一次）。
                idx = addr - 0x0100
                if idx < 0 or idx >= len(info):
                    continue
                raw = info[idx]
                show = raw - 0x10000 if kind == "s16" and raw > 32767 else raw
                if kind == "bits":
                    show = "0x%04X" % raw
                rec("ok", "D2", "0x%04X %s" % (addr, name), show, note)
            # 时钟专项：这是曾经的真盲区
            yy = info[0x2D] if len(info) > 0x32 else 0
            hh = info[0x30] if len(info) > 0x30 else 0
            if yy == 0:
                rec("warn", "D3", "主板时钟 0x012D~0x0132", "全 0",
                    "主板没设时钟（屏会沿用本机时间）")
            elif hh == 0 and info[0x31] == 0 and info[0x32] == 0:
                rec("warn", "D3", "主板时钟 0x012D~0x0132",
                    "%d-%d-%d 00:00:00" % (yy, info[0x2E], info[0x2F]),
                    "年月日有、时分秒全 0 —— 要么主板没写，要么被轮询长度截断")
            else:
                rec("ok", "D3", "主板时钟 0x012D~0x0132",
                    "%d-%02d-%02d %02d:%02d:%02d"
                    % (yy, info[0x2E], info[0x2F], hh, info[0x31], info[0x32]), "")

        # ================= D4 屏侧轮询口径 =================
        # ★ 为什么这一项要查源码：验完"主板能读到什么"还不够，还得确认
        #   "屏真的去读了"。2026-10-28 就出过一次 —— 点表 A 区到 0x0132，
        #   轮询却只读 48 字到 0x012F，时分秒三个字从来没读过，
        #   applyInfoBlock() 里越界拿 0 → 屏上主板时钟永远 00:00:00，
        #   不报错不告警，看着只是"对时没生效"。
        #   这种错在从站侧完全看不出来（从站答得好好的），只能对着源码查。
        print("\n【D4】屏侧轮询口径（读 backend.cpp 源码）")
        src = os.path.join(REPO, "qt-app", "src", "backend", "modbus_manager.cpp")
        try:
            code = open(src, encoding="utf-8").read()
        except OSError as e:
            rec("skip", "D4", "读 modbus_manager.cpp", str(e), "源码不在预期位置？")
            code = None
        if code:
            # 屏侧必须覆盖到的最后地址：配置区 0x003B、信息区 0x0132
            need = [(0x0000, 0x003B, "配置区"), (0x0100, 0x0132, "信息区")]
            found = {}
            for m in re.finditer(r"readHolding\(\s*(0x[0-9A-Fa-f]+)\s*,\s*(\d+)\s*\)", code):
                base = int(m.group(1), 16)
                qty = int(m.group(2))
                found[base] = qty
            for base, tail, label in need:
                qty = found.get(base)
                if qty is None:
                    rec("warn", "D4", "%s 轮询" % label, "源码里没找到 readHolding(0x%04X,…)" % base,
                        "可能改了调用方式，人工确认")
                    continue
                last = base + qty - 1
                if last < tail:
                    rec("fail", "D4", "%s 轮询 0x%04X+%d" % (label, base, qty),
                        "只覆盖到 0x%04X" % last,
                        "★点表到 0x%04X，缺 0x%04X~0x%04X → 那几个字段屏上恒为 0"
                        % (tail, last + 1, tail))
                else:
                    rec("ok", "D4", "%s 轮询 0x%04X+%d" % (label, base, qty),
                        "覆盖 0x%04X~0x%04X" % (base, last), "")


        # ================= E 写入回读 =================
        if args.write:
            print("\n【E】写入回读 —— 写测试值 → 回读 → 写回原值")
            if not cfg:
                rec("skip", "E", "写入回读", "配置区没读到", "先解决 A1")
            else:
                for addr, name, kind, dflt, rng, rw, note in CFG_SPEC:
                    if rw != "rw" or addr in NO_WRITE_ADDR or kind in ("time", "na"):
                        continue
                    if addr >= len(cfg):
                        continue
                    orig = cfg[addr]
                    # 选一个合法、可与原值区分的测试值
                    if rng:
                        cand = rng[0] if orig != rng[0] else rng[1]
                    elif kind == "bits":
                        cand = orig ^ 0x0001
                    elif kind == "s16":
                        cand = orig + 1 if orig < 30000 else orig - 1
                    else:
                        cand = orig + 1 if orig < 1000 else orig - 1
                    cand &= 0xFFFF
                    r1, e1 = L.write_reg(addr, cand)
                    if e1:
                        rec("fail", "E", "0x%04X %s 写 %d" % (addr, name, cand), e1,
                            "写不进去")
                        continue
                    back, e2 = L.read(addr, 1)
                    okw = back and back[0] == cand
                    # 无论成败都要写回原值
                    L.write_reg(addr, orig)
                    chk, _ = L.read(addr, 1)
                    restored = chk and chk[0] == orig
                    if not restored:
                        rec("fail", "E", "0x%04X %s 还原" % (addr, name),
                            "原值 %d" % orig, "★还原失败！需手工核对")
                    elif okw:
                        rec("ok", "E", "0x%04X %s" % (addr, name),
                            "%d→%d→%d" % (orig, cand, orig), "写入回读一致，已还原")
                    else:
                        rec("fail", "E", "0x%04X %s" % (addr, name),
                            "写 %d 回读 %s" % (cand, back[0] if back else "无"),
                            "★写进去的值没生效（夹边界？见 Q2）")
        else:
            rec("skip", "E", "写入回读", "未启用", "要验加 --write（会临时改参数）")

        # ================= F 线圈 =================
        print("\n【F】线圈 —— 点表无 0x01 读线圈，只能写后靠状态位间接验")
        if not args.write:
            rec("skip", "F", "线圈写入", "未启用", "要验加 --write")
        else:
            for coil, name, risk in COIL_SPEC:
                if risk == "高" and not args.unsafe_coils:
                    rec("skip", "F", "线圈 %d %s" % (coil, name), "风险高", "要测加 --unsafe-coils")
                    continue
                if coil in (8, 9):
                    rec("skip", "F", "线圈 %d %s" % (coil, name), "清除类",
                        "会真的清记录，单独手工测")
                    continue
                ok, err = L.write_coil(coil, True)
                if err:
                    rec("fail", "F", "线圈 %d %s 置位" % (coil, name), err, "")
                    continue
                # 1/2/3/4/5 是脉冲式：回读 0x0103 对应位
                time.sleep(0.3)
                back, _ = L.read(0x0103, 1)
                bit = {1: 0, 2: 1, 3: 2, 4: 3, 5: 4}.get(coil)
                if back and bit is not None:
                    on = bool(back[0] & (1 << bit))
                    rec("ok" if on else "warn", "F", "线圈 %d %s" % (coil, name),
                        "0x0103=0x%04X bit%d=%d" % (back[0], bit, on),
                        "" if on else "置位后状态位没变（可能被自动模式覆盖）")
                    L.write_coil(coil, False)
                else:
                    rec("ok", "F", "线圈 %d %s" % (coil, name), "已应答", "无对应状态位可回读")
    finally:
        L.close()

    # ================= 汇总 =================
    n_ok = sum(1 for r in RESULTS if r[0] == "ok")
    n_warn = sum(1 for r in RESULTS if r[0] == "warn")
    n_fail = sum(1 for r in RESULTS if r[0] == "fail")
    n_skip = sum(1 for r in RESULTS if r[0] == "skip")
    print("\n" + "=" * 78)
    print(" 结果: PASS %d / WARN %d / FAIL %d / SKIP %d" % (n_ok, n_warn, n_fail, n_skip))
    if n_fail:
        print("\n ★ 必须先看这几条（FAIL）：")
        for lv, tid, item, actual, verdict in RESULTS:
            if lv == "fail":
                print("   %-4s %-34s %s" % (tid, item, verdict))
    print("=" * 78, flush=True)

    if args.csv:
        with open(args.csv, "w", newline="", encoding="utf-8-sig") as f:
            w = csv.writer(f)
            w.writerow(["等级", "编号", "项", "实测", "判定"])
            for row in RESULTS:
                w.writerow([{"ok": "PASS", "warn": "WARN",
                             "fail": "FAIL", "skip": "SKIP"}[row[0]],
                            row[1], row[2], row[3], row[4]])
        print(" 报告已导出: %s" % args.csv)

    return 0 if n_fail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
