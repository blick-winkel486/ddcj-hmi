#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LCD_485 通道 · Modbus TCP 模拟从站（GD32 主板替身）
=====================================================
零依赖实现（不用 pymodbus），只做点表允许的三个功能码：
    0x03 读保持寄存器 / 0x06 写单寄存器 / 0x05 写单线圈

设计目标不是"能通就行"，而是能主动制造故障：
    超时、异常码 0x02/0x03、断连、慢响应、静默丢弃、夹边界、半帧、CRC 错…
    —— 用来验主站的降级、重连、以及**异常提示到底准不准**。

★ 2026-10-28 起故障从"几个开关"扩成「异常应答矩阵」。
  每个模式对应主板方 Q1~Q11 里的一种可能回答，全部可预先跑一遍 ——
  这样"主板怎么答"就不再是阻塞项，屏侧每种分支都是验过的。
  完整清单见下面的 FAULT_INFO，或控制台输入 help。

协议口径见 ../02_寄存器映射/寄存器映射表.md

用法:
    python modbus_slave_sim.py                  # 0.0.0.0:5020, unit 1
    python modbus_slave_sim.py --port 5020
    python modbus_slave_sim.py --fault timeout  # 启动即注入
    python modbus_slave_sim.py --quiet

运行中可在控制台输入（回车执行）:
    help / dump / stats / quit
    fault <模式>                # 见 FAULT_INFO；写 _fault.txt 也能热切换（300ms 生效）
    verbose                     # 开关逐帧 [RD ] 日志（默认关，防管道写满卡住从站）
    set   0x0038 1              # 直接改寄存器（只对"不会被 refresh 覆盖"的静态区有效）
    force 0x0106 15             # 把某一位钉住为 1（动态区唯一可靠手段，如人体感应）
    force 0x0106 15 off         # 钉住为 0
    force 0x0106 =32768         # 整个寄存器钉成固定值
    unforce 0x0106 | unforce all
"""

import argparse
import math
import random
import socket
import struct
import sys
import threading
import time

# ---------------------------------------------------------------- 基础数据
LOCK = threading.RLock()
REG = {}          # addr -> int(0..0xFFFF)
COIL = {}         # coil -> 0/1
FAULT = {"mode": "none"}   # none / timeout / exc02 / exc03 / close / slow
STATS = {"req": 0, "err": 0}
RUNNING = {"on": True}
QUIET = {"on": False}
VERBOSE = {"on": False}   # true 时才逐帧打印 [RD ]（见 vlog 注释）

# 强制覆盖（测试用）：把 refresh() 每秒重算的动态量钉住
#   bits[addr] = (置位掩码, 清零掩码)    regs[addr] = 固定值
FORCE = {"bits": {}, "regs": {}}

# 帧序号（slowrand 用：每 5 帧慢 1 帧）。不放进 STATS：
# STATS["req"] 只在 handle_pdu 里加，而被故障丢弃的帧根本走不到那儿。
FRAME_SEQ = {"n": 0}

UNIT_ID = 1
PORT = 5020

# 允许访问的地址区间（越界回 0x02 非法地址）
AREAS = [
    (0x0000, 0x003B),   # 基本配置参数区（R/W）
    (0x0100, 0x0132),   # 设备信息区（只读）
    (0x0200, 0x02A0),   # 事件记录 161 字
    (0x0D00, 0x0D8C),   # 操作记录 141 字
]
READONLY = [(0x0100, 0x0132)]   # 只读区：写入回 0x03

# 12 点无线测温顺序：A1,B1,C1,A2,B2,C2,A3,B3,C3,A4,B4,C4
T_BASE = [31.0, 33.0, 36.0, 32.0, 34.0, 30.0, 35.0, 29.0, 33.0, 31.0, 34.0, 32.0]
T_ALARM_POINT = 2    # C1 超门限（演示告警色标）
T_OFFLINE_POINT = 7  # B3 失联（演示离线置灰）


def in_areas(addr, qty=1):
    for a, b in AREAS:
        if addr >= a and addr + qty - 1 <= b:
            return True
    return False


def is_readonly(addr):
    for a, b in READONLY:
        if a <= addr <= b:
            return True
    return False


def log(msg):
    if not QUIET["on"]:
        print(msg, flush=True)


# ---------------------------------------------------------------- 故障热切换
# 从站常以后台任务形式跑（stdin 不可交互），控制台命令敲不进去。
# 所以再给一条"改文件即生效"的通道：写 _fault.txt 一行模式名，300ms 内生效。
# 自动化脚本/验证流程用它切故障，不用反复杀进程重启。
#
# ★ 2026-10-28 扩充成「异常应答矩阵」。
#   动机：主板方那份 Q1~Q11 没回之前，屏侧的异常处理只能算"机制对、行为未验"。
#   与其干等，不如把主板**每一种可能的回答**都做成一个模式先跑一遍 ——
#   哪天对方回话，我们只需要对一下"他选的哪一档"，而不是从零验。
#
#   两类模式，别混：
#     · 全局打瘫（timeout/exc02/exc03/slow…）：连读也一起打，主站判"通信中断"、
#       界面按设计锁死控制 —— 这是验降级与重连的，不是验单条写失败。
#     · 局部发作（pickysilent/all_exc03/exc04/clamp…）：**只在请求非法时才发作**，
#       合法请求照常应答，链路保持健康。验"拒写提示对不对"必须用这一组。
FAULT_INFO = {
    # ---- 正常 ----
    "none":        "正常应答",
    # ---- 全局打瘫 ----
    "timeout":     "完全不回包 → 主站判超时/通信中断",
    "exc02":       "一律回 0x02（含合法请求）",
    "exc03":       "一律回 0x03（含合法请求）",
    "close":       "主动断开连接（仅 TCP 有意义）",
    "slow":        "全局延迟 800 ms",
    # ---- 链路劣化（复现真 485 上会遇到的物理层问题）----
    "slow300":     "应答延迟 300 ms —— 在主站超时以内，验主站不会误判",
    "slow800":     "应答延迟 800 ms —— 每帧都慢。连超 3 次主站就判通信中断、停轮询，"
                   "所以这个模式验的是「降级与重连」，**撞不出迟到帧**",
    "slowrand":    "★每 5 帧里**连续 2 帧**慢（800 ms），其余正常 —— 这才是真实现场"
                   "（干扰会持续一小段，不会只打一帧）。链路保持健康、请求持续在途，"
                   "迟到的响应才会撞上后面那笔在途请求，是验事务校验的唯一有效模式",
    "halfframe":   "只回响应的前一半就停 —— 模拟 120Ω 终端缺失/线太长导致的波形塌陷",
    "badcrc":      "CRC 高低字节故意写反 —— 主站必须丢弃，不能\"收到就信\"",
    "sticky":      "连回两帧、中间不留静默 —— 验主站 3.5 字符切帧失效时的粘帧兜底",
    "garbage":     "回一段垃圾字节 —— 模拟总线上有别的设备在说话（地址/波特率撞车）",
    # ---- 局部发作（只在请求非法时）—— 对应 Q1~Q5 的每种答案 ----
    "pickysilent": "Q1/Q2 选\"静默丢弃\"：非法地址/非法值不回异常码，合法请求照常",
    "clamp":       "Q2 选\"夹到边界后静默接受\"：超范围值被夹紧并回显夹紧值（★最危险）",
    "all_exc03":   "Q3 选\"一律回 0x03\"：地址错和值错都回 0x03，无法区分点表版本",
    "exc04":       "Q4 闭锁条件不满足回 0x04",
    "exc06":       "Q5 忙，回 0x06",
}

# 允许的写范围（点表 §2 里写明了上下限的项）。
# clamp 模式按这张表夹紧；点表全量验收工具也读它。
LIMITS = {
    0x0000: (1, 247),      # MODULE_ADDR 模块地址 1~247
    0x0019: (0, 3),        # SENSOR2_TYPE 0不用/1弧光/2烟感/3机械特性
    0x0038: (0, 60),       # BACKLIGHT_SET 背光延时 0~60 min（0=常亮）
    0x0039: (1, 9999),     # ADMIN_CODE 管理员密码 1~9999
}
# 允许用 clamp 夹的"值超范围"语义：点表只给了这 4 项范围，其余项无从判断，
# 一律当合法（宁可漏夹，也不要凭空编一个上下限出来）。

ALL_MODES = set(FAULT_INFO) | {"w_" + m for m in FAULT_INFO} | {"w_close"}


def fault_file_thread(path):
    # ★ 启动时先把文件当前内容读进来当 last，**但不应用**。
    #   老实现里 last 初值是 None，第一次读到残留的 _fault.txt（常是上次留下的
    #   "none"）就当成"变化了"，立刻覆盖命令行 --fault —— 于是
    #   `--fault slow800` 启动、banner 也印着 slow800，实际却按 none 在跑，
    #   脚本侧看到的是"一条延迟都没有"（2026-10-28 在这上面白查了一轮）。
    #   语义应该是：命令行给的是初始值，文件只负责**后续的变更**。
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().strip().splitlines()
        last = lines[0].strip() if lines else ""
    except OSError:
        last = ""
    while RUNNING["on"]:
        try:
            with open(path, encoding="utf-8") as f:
                cur = f.read().strip().splitlines()
                cur = cur[0].strip() if cur else ""
        except OSError:
            cur = ""
        if cur and cur != last:
            last = cur
            if cur in ALL_MODES:
                FAULT["mode"] = cur
                log("[CTRL] (文件) 故障模式 = %s —— %s"
                    % (cur, FAULT_INFO.get(cur, "")))
            else:
                log("[CTRL] (文件) 忽略未知模式: %s" % cur)
        time.sleep(0.3)


# 逐帧读日志默认关闭。原因（实测 2026-10-27）：从站被当成后台任务、stdout 走管道时，
# 每 500ms 一条 [RD ] 会把管道写满，print() 阻塞在 write() 上 → 回帧延迟 → 主站侧
# 误报"超时/事务号不匹配"，看起来像协议 bug，其实是测试夹具自己憋死了从站。
# 需要看轮询时在控制台敲 verbose 打开即可；写/连接/故障日志不受影响，始终打印。
def vlog(msg):
    if VERBOSE["on"] and not QUIET["on"]:
        print(msg, flush=True)


# ---------------------------------------------------------------- 初始化
def init_registers():
    with LOCK:
        REG.clear()
        COIL.clear()

        # --- 配置区 0x0000~0x003B ---
        cfg = {
            0x0000: 1, 0x0001: 9600, 0x0002: 600, 0x0003: 600, 0x0004: 900,
            0x0005: 50, 0x0006: 150, 0x0007: 800, 0x0008: 500,
            0x0009: 50, 0x000A: 150, 0x000B: 800, 0x000C: 500,
            0x0013: 900, 0x0014: 30, 0x0015: 30, 0x0016: (-30) & 0xFFFF, 0x0017: 500,
            0x0018: 0x0007,      # 加热1/2 + 除湿 自动，排风手动
            0x0019: 1,           # 接口2 = 弧光
            0x001C: 0, 0x001D: 0,
            0x0036: 0, 0x0037: 0x0001, 0x0038: 5, 0x0039: 1234, 0x003A: 11, 0x003B: 0,
        }
        for a, v in cfg.items():
            REG[a] = v & 0xFFFF
        # 12 点地址配对（0x001E~0x0035，24 字）：高字节=地址高，低字节=地址低
        for i in range(12):
            REG[0x001E + i * 2] = 0x0000
            REG[0x001E + i * 2 + 1] = (i + 1) & 0xFF

        # --- 记录区：造 3 条示例（结构见映射表 §4，字段排布为【假设】）---
        now = time.localtime()
        ym = now.tm_year
        for i in range(20):
            base = 0x0200 + i * 8
            if i < 3:
                REG[base + 0] = ym
                REG[base + 1] = now.tm_mon
                REG[base + 2] = max(1, now.tm_mday - i)
                REG[base + 3] = now.tm_hour
                REG[base + 4] = now.tm_min
                REG[base + 5] = now.tm_sec
                REG[base + 6] = 1 + i        # 事件类型码
                REG[base + 7] = 0            # 参数
            else:
                for k in range(8):
                    REG[base + k] = 0
        REG[0x0200 + 160] = 3                # 末字 = 有效条数

        for i in range(20):
            base = 0x0D00 + i * 7
            if i < 2:
                REG[base + 0] = ym
                REG[base + 1] = now.tm_mon
                REG[base + 2] = now.tm_mday
                REG[base + 3] = now.tm_hour
                REG[base + 4] = now.tm_min
                REG[base + 5] = now.tm_sec
                REG[base + 6] = 10 + i       # 操作码
            else:
                for k in range(7):
                    REG[base + k] = 0
        REG[0x0D00 + 140] = 2

        for c in (1, 2, 3, 4, 5, 7, 8, 9, 11, 13, 14):
            COIL[c] = 0


def refresh():
    """按秒刷新动态量。所有量都从物理意义出发，不用纯随机。"""
    t = time.time()
    with LOCK:
        # 温湿度：正弦慢漂 + 小噪声
        t1 = 25.0 + 3.0 * math.sin(t / 300.0) + random.uniform(-0.3, 0.3)
        t2 = 27.0 + 3.0 * math.sin(t / 420.0 + 1.2) + random.uniform(-0.3, 0.3)
        h1 = 55.0 + 10.0 * math.sin(t / 600.0 + 0.5) + random.uniform(-1.0, 1.0)
        h2 = 60.0 + 10.0 * math.sin(t / 660.0 + 2.0) + random.uniform(-1.0, 1.0)

        REG[0x0107] = int(round(t1 * 10)) & 0xFFFF
        REG[0x0108] = int(round(h1 * 10)) & 0xFFFF
        REG[0x0109] = int(round(t2 * 10)) & 0xFFFF
        REG[0x010A] = int(round(h2 * 10)) & 0xFFFF

        # 12 点无线测温
        alm_th = REG.get(0x0002, 600) / 10.0
        wt_online = 0
        alm2 = 0
        for i, base in enumerate(T_BASE):
            v = base + 2.0 * math.sin(t / 500.0 + i * 0.7) + random.uniform(-0.4, 0.4)
            if i == T_ALARM_POINT:
                v = max(v, alm_th + 2.0)
            online = (i != T_OFFLINE_POINT)
            if online:
                wt_online |= (1 << i)
                if v >= alm_th:
                    alm2 |= (1 << i)
            REG[0x010B + i] = int(round(v * 10)) & 0xFFFF
        REG[0x0125] = wt_online

        # 局放：AA / TEV / UHF
        aa = 30 + int(4 * math.sin(t / 240.0))
        tev = 25 + int(4 * math.sin(t / 260.0 + 1.0))
        uhf = -33 + int(4 * math.sin(t / 280.0 + 2.0))
        REG[0x0117] = 120 + int(t / 60) % 50      # 次数慢增
        REG[0x0118] = aa
        REG[0x0119] = aa - 3
        REG[0x011A] = 1 if aa >= REG.get(0x0014, 30) else 0
        REG[0x011B] = 80 + int(t / 90) % 40
        REG[0x011C] = tev
        REG[0x011D] = tev - 2
        REG[0x011E] = 1 if tev >= REG.get(0x0015, 30) else 0
        REG[0x011F] = 40 + int(t / 120) % 30
        REG[0x0120] = uhf & 0xFFFF
        REG[0x0121] = (uhf - 2) & 0xFFFF
        uhf_th = struct.unpack('h', struct.pack('H', REG.get(0x0016, 0)))[0]
        REG[0x0122] = 1 if uhf >= uhf_th else 0

        # 弧光 / 烟感
        REG[0x0123] = 120
        REG[0x0124] = 80

        # 开入：稳定态（合位=1、分位=0、工作位置、已储能）
        sw1 = (1 << 0) | (1 << 3) | (1 << 5)
        sw1 |= (1 << 7)                       # 高压带电合成位
        REG[0x0100] = sw1

        # 继电器：由温湿度门限推导（自动模式）
        relay = 0
        if t1 < REG.get(0x0005, 50) / 10.0:
            relay |= 1 << 0
        if t2 < REG.get(0x0009, 50) / 10.0:
            relay |= 1 << 1
        if t1 > 40 or t2 > 40:
            relay |= 1 << 2
        if h1 > REG.get(0x0007, 800) / 10.0:
            relay |= 1 << 3
        alm_t1 = t1 * 10 >= REG.get(0x0003, 600)
        alm_h1 = h1 >= REG.get(0x0004, 900)
        alm_t2 = t2 * 10 >= REG.get(0x0003, 600)
        alm_h2 = h2 >= REG.get(0x0004, 900)
        if alm_t1 or alm_h1 or alm_t2 or alm_h2:
            relay |= 1 << 5
        relay |= (1 << 6)                     # 带电闭锁状态
        REG[0x0103] = relay

        # 告警位
        alm1 = 0
        if alm_t1 or alm_h1 or alm_t2 or alm_h2 or alm2:
            alm1 |= (1 << 14)                 # 总告警
        REG[0x0101] = alm1
        alm2_word = alm2
        if alm_h2:
            alm2_word |= 1 << 15
        if alm_t2:
            alm2_word |= 1 << 14
        if alm_h1:
            alm2_word |= 1 << 13
        if alm_t1:
            alm2_word |= 1 << 12
        REG[0x0102] = alm2_word

        # 人体感应：每 120 s 的前 10 s 有人
        human = (int(t) % 120) < 10
        periph = 0
        for bit in (1, 2, 3, 4, 5, 6, 9, 10):   # 无线/温湿度1/2/弧光/局放/烟感/触摸屏/语音
            periph |= 1 << bit
        if human:
            periph |= 1 << 15
        REG[0x0106] = periph

        # 挂牌/闭锁状态
        # 挂牌状态 0x0104：0停电 1送电 2已接地 3禁止合闸/有人操作
        # ★点表缺陷：挂牌(线圈14)与禁止合闸(线圈13)共用 0x0104=3 这一个状态位，
        #   屏侧无法分别回读，只能"谁最后操作谁占位"。
        if COIL.get(13) or COIL.get(14):
            REG[0x0104] = 3
        else:
            REG[0x0104] = 1
        REG[0x0105] = REG.get(0x0200 + 160, 0)
        REG[0x0126] = (REG.get(0x0126, 0) + 1) & 0xFFFF

        # 主板时钟
        lt = time.localtime()
        REG[0x012D] = lt.tm_year
        REG[0x012E] = lt.tm_mon
        REG[0x012F] = lt.tm_mday
        REG[0x0130] = lt.tm_hour
        REG[0x0131] = lt.tm_min
        REG[0x0132] = lt.tm_sec

        # ---- 强制覆盖放在最后：本帧重算完再钉住，否则会被上面的赋值冲掉 ----
        for a, (sm, cm) in FORCE["bits"].items():
            REG[a] = (REG.get(a, 0) | sm) & (~cm & 0xFFFF)
        for a, v in FORCE["regs"].items():
            REG[a] = v & 0xFFFF


# ---------------------------------------------------------------- 协议处理
def exc(fc, code):
    return bytes([(fc | 0x80) & 0xFF, code])


def validate(pdu):
    """判断一帧请求是否合法。返回 (status, detail)。

    status:
        "ok"      合法，可以执行
        "badaddr" 非法地址        → Modbus 0x02
        "badval"  非法值/只读     → Modbus 0x03
        "badfc"   不支持的功能码  → Modbus 0x01

    为什么要单独抽出来：故障矩阵里 pickysilent / all_exc03 / clamp 这些模式
    必须**先知道请求非不非法**再决定怎么演。原来合法性判断和"执行"揉在
    handle_pdu 里，外面根本没法插手 —— 只能一刀切地打瘫全部请求。

    ★ 这里的口径必须和 handle_pdu 完全一致，否则会出现
      "validate 说 ok、handle_pdu 却回 0x02" 的自相矛盾。所以 handle_pdu
      已改为只调本函数、不再自己判。
    """
    if not pdu:
        return ("badval", None)
    fc = pdu[0]
    if fc == 0x03:
        if len(pdu) < 5:
            return ("badval", None)
        addr, qty = struct.unpack(">HH", pdu[1:5])
        if qty < 1 or qty > 125 or not in_areas(addr, qty):
            return ("badaddr", ("addr=0x%04X qty=%d" % (addr, qty)))
        return ("ok", None)
    if fc == 0x06:
        if len(pdu) < 5:
            return ("badval", None)
        addr, val = struct.unpack(">HH", pdu[1:5])
        if not in_areas(addr):
            return ("badaddr", ("addr=0x%04X" % addr))
        if is_readonly(addr):
            return ("badval", ("只读区 addr=0x%04X" % addr))
        if addr == 0x003B:
            return ("badval", ("FLASH_INIT 写保护"))
        if addr in LIMITS:
            lo, hi = LIMITS[addr]
            if not (lo <= val <= hi):
                return ("badval", ("addr=0x%04X val=%d 超出 %d~%d" % (addr, val, lo, hi)))
        return ("ok", None)
    if fc == 0x05:
        if len(pdu) < 5:
            return ("badval", None)
        coil, val = struct.unpack(">HH", pdu[1:5])
        if coil not in COIL:
            return ("badaddr", ("coil=%d" % coil))
        if val not in (0xFF00, 0x0000):
            return ("badval", ("coil=%d val=0x%04X" % (coil, val)))
        return ("ok", None)
    return ("badfc", None)


def clamp_pdu(pdu):
    """按 LIMITS 把超范围的值夹到边界。返回 (新 pdu, 原值, 夹后值)；没夹则原值=夹后值。"""
    if len(pdu) < 5:
        return (pdu, None, None)
    fc = pdu[0]
    if fc != 0x06:
        return (pdu, None, None)
    addr, val = struct.unpack(">HH", pdu[1:5])
    if addr not in LIMITS:
        return (pdu, None, None)
    lo, hi = LIMITS[addr]
    if lo <= val <= hi:
        return (pdu, val, val)
    nv = lo if val < lo else hi
    out = bytes([fc]) + struct.pack(">HH", addr, nv)
    return (out, val, nv)


def plan_frame(pdu, mode):
    """决定这一帧怎么答。TCP / RTU 两个从站共用，避免两套口径。

    返回 dict:
        action : "normal" | "drop" | "exc" | "truncate" | "badcrc" | "sticky" | "garbage"
        delay  : 回包前等多少秒
        exc_code: action=="exc" 时的异常码
        trunc_n: action=="truncate" 时截到多少字节（None = 一半）
        note   : 写日志用

    ★ mode 的 w_ 前缀（写专属）在这里统一剥掉：调用方只在"这帧不是写"时
      把 mode 换成 none，剥前缀的活儿归本函数 —— 否则 w_exc03 会因为
      "不在 FAULT_INFO 里"被当成未知模式、直接正常应答，
      表现为「切了 w_ 模式却毫无反应」（2026-10-28 就是这么踩的）。
    """
    base = {"action": "normal", "delay": 0.0, "exc_code": None,
            "trunc_n": None, "note": ""}
    if mode.startswith("w_"):
        mode = mode[2:]
    if mode not in FAULT_INFO or mode == "none":
        return base

    # ---- 链路劣化 / 全局打瘫：不看请求合法性，每帧都发作 ----
    if mode == "timeout":
        return dict(base, action="drop", note="不回包")
    if mode == "close":
        return dict(base, action="drop", note="断链(等价不回包)")
    if mode in ("exc02", "exc03"):
        code = 0x02 if mode == "exc02" else 0x03
        return dict(base, action="exc", exc_code=code, note="一律回 0x%02X" % code)
    if mode == "slow":
        return dict(base, delay=0.8, note="延迟 800ms")
    if mode == "slow300":
        return dict(base, delay=0.3, note="延迟 300ms(超时内)")
    if mode == "slow800":
        return dict(base, delay=0.8, note="延迟 800ms(超时外→每帧都慢)")
    if mode == "slowrand":
        # 每 5 帧里连续 2 帧慢。★ 为什么必须是"连续 2 帧"：
        #   · slow800（每帧都慢）→ 主站连超 3 次就判"通信中断"停轮询，
        #     迟到的响应到达时已无在途请求，被直接丢掉，走不到事务校验；
        #   · 只慢 1 帧也不行 → 下一帧 7 ms 就回了，800 ms 时同样没有在途请求。
        #   只有"前一帧的响应还在路上、后一帧也还没回来"时，
        #   迟到帧才会被当成后一笔的响应 —— 这才是要防的那个错配。
        FRAME_SEQ["n"] += 1
        if FRAME_SEQ["n"] % 5 in (3, 4):
            return dict(base, delay=0.8,
                        note="偶发延迟 800ms(第%d帧，连发2帧)" % FRAME_SEQ["n"])
        return base
    if mode == "halfframe":
        return dict(base, action="truncate", note="只回一半")
    if mode == "badcrc":
        return dict(base, action="badcrc", note="CRC 高低字节写反")
    if mode == "garbage":
        return dict(base, action="garbage", note="回垃圾字节")
    if mode == "sticky":
        return dict(base, action="sticky", note="两帧连发无静默")

    # ---- 局部发作：合法请求照常，只有非法的才按主板的坏习惯处理 ----
    st, _ = validate(pdu)
    if st == "ok":
        return base
    if mode == "pickysilent":
        return dict(base, action="drop", note="非法请求静默丢弃")
    if mode == "all_exc03":
        return dict(base, action="exc", exc_code=0x03, note="一律 0x03")
    if mode == "exc04":
        return dict(base, action="exc", exc_code=0x04, note="闭锁/故障 0x04")
    if mode == "exc06":
        return dict(base, action="exc", exc_code=0x06, note="忙 0x06")
    # clamp 不属于"发作"，它改的是请求本身，见 clamp_pdu()
    return base


def handle_pdu(pdu):
    """输入 PDU（不含 MBAP），返回响应 PDU。只处理合法请求；
    不合法的一律按 Modbus 标准给异常码 —— 合法性判断统一走 validate()。"""
    if not pdu:
        return exc(0, 0x03)
    fc = pdu[0]
    STATS["req"] += 1

    st, detail = validate(pdu)
    if st == "badfc":
        STATS["err"] += 1
        log("  [ERR] 0x01 不支持的功能码 0x%02X" % fc)
        return exc(fc, 0x01)
    if st == "badaddr":
        STATS["err"] += 1
        log("  [ERR] 0x02 非法地址 %s" % (detail or ""))
        return exc(fc, 0x02)
    if st == "badval":
        STATS["err"] += 1
        log("  [ERR] 0x03 非法值/只读 %s" % (detail or ""))
        return exc(fc, 0x03)

    if fc == 0x03:
        addr, qty = struct.unpack(">HH", pdu[1:5])
        with LOCK:
            body = bytearray()
            for i in range(qty):
                body += struct.pack(">H", REG.get(addr + i, 0))
        return bytes([0x03, qty * 2]) + bytes(body)

    if fc == 0x06:
        addr, val = struct.unpack(">HH", pdu[1:5])
        with LOCK:
            REG[addr] = val & 0xFFFF
            log("  [WR] 0x%04X = %d (0x%04X)" % (addr, val, val))
            # 写后动作模拟
            if addr == 0x001C and (val & 0xFF) == 0x10:
                REG[0x0200 + 160] = 0
                log("  [ACT] 清事件记录")
            if addr == 0x001D and (val & 0xFF) == 0x10:
                log("  [ACT] 装置复归")
            if addr == 0x0036:
                REG[0x0036] = 0          # 语音位域执行后自动清 0
        return pdu[:5]

    if fc == 0x05:
        coil, val = struct.unpack(">HH", pdu[1:5])
        with LOCK:
            COIL[coil] = 1 if val == 0xFF00 else 0
            # 线圈 8/9 是「瞬时命令」：主板收到即执行，线圈自己回 0。
            # ★ 2026-10-28 修：这里原来只置位、什么也不做，于是主站
            #   "清除事件记录"回读 0x0105 永远是 3，被 3.5s 超时判成
            #   nochange（"主板已应答但状态未变化"）——看着像主板闭锁，
            #   其实是夹具没实现动作。清记录类的验证全靠夹具，必须真清。
            if COIL[coil] and coil == 8:
                for k in range(161):                 # 20 条 ×8 字 + 末字条数
                    REG[0x0200 + k] = 0
                log("  [ACT] 清事件记录 → 0x0200 区清零，0x0105=0")
                COIL[coil] = 0
            elif COIL[coil] and coil == 9:
                for k in range(141):                 # 20 条 ×7 字 + 末字条数
                    REG[0x0D00 + k] = 0
                log("  [ACT] 清操作记录 → 0x0D00 区清零")
                COIL[coil] = 0
            log("  [COIL] %d = %d" % (coil, COIL[coil]))
            refresh()   # ★线圈变化立即派生到状态位(0x0104 等)，不等下一秒
        return pdu[:5]

    return exc(fc, 0x01)


def recv_exact(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf += chunk
    return buf


def serve_client(sock, addr):
    log("[CONN] %s:%d 已连接" % addr)
    try:
        while RUNNING["on"]:
            head = recv_exact(sock, 7)
            if head is None:
                break
            tid, pid, length, unit = struct.unpack(">HHHB", head)
            if length < 2 or length > 260:
                break
            body = recv_exact(sock, length - 1)
            if body is None:
                break

            mode = FAULT["mode"]
            is_write = bool(body) and body[0] in (0x05, 0x06)
            # ★ 写专属故障（w_ 前缀）：只掐写请求、读照旧。
            #   为什么需要：全局 exc03/timeout 会把读也一起打瘫 → 主站判"通信中断" →
            #   界面按设计锁死控制（高压设备该锁），结果用户根本点不到下发按钮，
            #   "拒写/下发失败"这条分支永远测不到。w_ 模式让链路保持健康，只让
            #   那一条写失败，才是真实现场（主板对某动作闭锁、写帧丢失、写时掉线）。
            if mode.startswith("w_") and not is_write:
                mode = "none"
            if mode == "close" or (mode == "w_close" and is_write):
                log("[FAULT] %s -> 主动断开" % mode)
                break
            if unit != UNIT_ID:
                log("[SKIP] unit=%d != %d，不响应" % (unit, UNIT_ID))
                continue

            plan = plan_frame(body, mode)
            if plan["delay"]:
                time.sleep(plan["delay"])
                log("[FAULT] %s -> %s" % (mode, plan["note"]))
            act = plan["action"]
            if act == "drop":
                log("[FAULT] %s -> %s fc=0x%02X" % (mode, plan["note"], body[0]))
                continue
            if act in ("truncate", "badcrc", "sticky"):
                # 这三个是 RTU 物理层的病（没有长度字段、靠 CRC+静默切帧）。
                # TCP 有 MBAP 长度字段和事务号，硬演这三种只会得到"看着没效果"，
                # 不如直说 —— 免得有人在 TCP 上切了没反应以为夹具坏了。
                log("[FAULT] %s 仅对 RTU 通道有效（TCP 有 MBAP 长度字段），本帧正常应答" % mode)
                act = "normal"
            if act == "garbage":
                log("[FAULT] %s -> %s" % (mode, plan["note"]))
                import random as _r
                junk = bytes(_r.randrange(256)
                             for _ in range(_r.choice([8, 12, 20])))
                sock.sendall(junk)
                continue

            if act == "exc":
                resp = exc(body[0], plan["exc_code"])
                log("[FAULT] %s -> 异常码 0x%02X" % (mode, plan["exc_code"]))
            else:
                req = body
                if mode == "clamp":
                    req, ov, nv = clamp_pdu(body)
                    if ov is not None and ov != nv:
                        a = struct.unpack(">H", body[1:3])[0]
                        log("[FAULT] clamp -> 0x%04X 写的 %d 被夹成 %d（屏上会显示原值！）"
                            % (a, ov, nv))
                resp = handle_pdu(req)

            out = struct.pack(">HHHB", tid, 0, len(resp) + 1, unit) + resp
            sock.sendall(out)
            if act == "normal" and not (resp[0] & 0x80):
                fc = body[0]
                if fc == 0x03:
                    a, q = struct.unpack(">HH", body[1:5])
                    vlog("[RD ] fc=03 addr=0x%04X qty=%d -> %d B" % (a, q, len(resp)))
                elif fc == 0x06:
                    log("[WR ] fc=06 addr=0x%04X" % struct.unpack(">H", body[1:3])[0])
                elif fc == 0x05:
                    log("[COIL] fc=05 coil=%d" % struct.unpack(">H", body[1:3])[0])
    except (ConnectionResetError, BrokenPipeError, OSError) as ex:
        log("[CONN] 异常断开: %s" % ex)
    finally:
        try:
            sock.close()
        except OSError:
            pass
        log("[CONN] %s:%d 已断开" % addr)


def console_thread():
    for line in sys.stdin:
        cmd = line.strip().split()
        if not cmd:
            continue
        op = cmd[0].lower()
        if op == "quit":
            RUNNING["on"] = False
            break
        elif op == "help":
            print("命令: fault <模式>           异常应答矩阵，见下")
            print("      verbose                开关逐帧 [RD ] 日志(默认关)")
            print("      set   0x0038 1        (只对静态区有效)")
            print("      force 0x0106 15 [off] (把位钉住, 动态区唯一可靠手段)")
            print("      force 0x0106 =32768   (整寄存器钉成固定值)")
            print("      unforce 0x0106 | unforce all")
            print("      dump | stats | quit")
            print("")
            print("  异常应答矩阵（前 4 个是老模式，其余为 2026-10-28 新增）:")
            for k in FAULT_INFO:
                print("    %-13s %s" % (k, FAULT_INFO[k]))
            print("    以上均可加 w_ 前缀 = 只对写请求生效（读照旧，链路保持健康）")
        elif op == "fault" and len(cmd) >= 2:
            if cmd[1] not in ALL_MODES:
                print("未知模式 %s，输入 help 看全部" % cmd[1])
            else:
                FAULT["mode"] = cmd[1]
                log("[CTRL] 故障模式 = %s —— %s" % (cmd[1], FAULT_INFO.get(cmd[1], "")))
        elif op == "verbose":
            VERBOSE["on"] = not VERBOSE["on"]
            log("[CTRL] 逐帧日志 = %s" % ("开" if VERBOSE["on"] else "关"))
        elif op == "dump":
            with LOCK:
                for a in sorted(REG):
                    if 0x0100 <= a <= 0x0132 or a < 0x003C:
                        print("  0x%04X = %5d (0x%04X)" % (a, REG[a], REG[a]))
        elif op == "set" and len(cmd) >= 3:
            try:
                a = int(cmd[1], 0)
                v = int(cmd[2], 0)
                with LOCK:
                    REG[a] = v & 0xFFFF
                log("[CTRL] 0x%04X = %d" % (a, v))
            except ValueError:
                print("用法: set 0x0038 1  (注意: 0x0100~0x0132 区每秒被 refresh 重算, 要钉住请用 force)")
        elif op == "force" and len(cmd) >= 3:
            try:
                a = int(cmd[1], 0)
                if cmd[2].startswith("="):
                    v = int(cmd[2][1:], 0)
                    with LOCK:
                        FORCE["regs"][a] = v & 0xFFFF
                        FORCE["bits"].pop(a, None)
                        REG[a] = v & 0xFFFF
                    log("[CTRL] 强制 0x%04X = %d (0x%04X) 保持" % (a, v & 0xFFFF, v & 0xFFFF))
                else:
                    bit = int(cmd[2], 0)
                    if not 0 <= bit <= 15:
                        raise ValueError
                    off = len(cmd) >= 4 and cmd[3].lower() in ("off", "0", "clear")
                    with LOCK:
                        sm, cm = FORCE["bits"].get(a, (0, 0))
                        if off:
                            cm |= (1 << bit); sm &= ~(1 << bit)
                        else:
                            sm |= (1 << bit); cm &= ~(1 << bit)
                        FORCE["bits"][a] = (sm, cm)
                        FORCE["regs"].pop(a, None)
                        REG[a] = (REG.get(a, 0) | sm) & (~cm & 0xFFFF)
                    log("[CTRL] 0x%04X bit%d 钉为 %s" % (a, bit, "0" if off else "1"))
            except (ValueError, IndexError):
                print("用法: force 0x0106 15 [off] | force 0x0106 =32768")
        elif op == "unforce" and len(cmd) >= 2:
            with LOCK:
                if cmd[1].lower() == "all":
                    FORCE["bits"].clear(); FORCE["regs"].clear()
                    log("[CTRL] 取消全部强制")
                else:
                    try:
                        a = int(cmd[1], 0)
                    except ValueError:
                        print("用法: unforce 0x0106 | unforce all"); continue
                    FORCE["bits"].pop(a, None); FORCE["regs"].pop(a, None)
                    log("[CTRL] 取消 0x%04X 的强制" % a)
        elif op == "stats":
            print("[STATS] req=%d err=%d" % (STATS["req"], STATS["err"]))
        else:
            print("未知命令，输入 help")


def main():
    global PORT, UNIT_ID
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=5020)
    ap.add_argument("--unit", type=int, default=1)
    ap.add_argument("--fault", default="none", choices=sorted(ALL_MODES),
                    help="异常应答矩阵里的模式名，见 FAULT_INFO / 控制台 help")
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--fault-file", default="_fault.txt",
                    help="该文件内容即故障模式，改文件即热切换（默认脚本目录下 _fault.txt）")
    args = ap.parse_args()
    PORT, UNIT_ID = args.port, args.unit
    FAULT["mode"] = args.fault
    QUIET["on"] = args.quiet

    init_registers()
    refresh()

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((args.host, args.port))
    srv.listen(8)
    srv.settimeout(0.5)

    print("=" * 58)
    print(" LCD_485 Modbus TCP 模拟从站 (GD32 替身)")
    print(" 监听 %s:%d  unit=%d  功能码 0x03/0x06/0x05" % (args.host, args.port, args.unit))
    print(" 故障模式: %s   输入 help 看控制台命令" % FAULT["mode"])
    print("=" * 58, flush=True)

    threading.Thread(target=console_thread, daemon=True).start()
    threading.Thread(target=fault_file_thread, args=(args.fault_file,), daemon=True).start()

    last = 0.0
    try:
        while RUNNING["on"]:
            try:
                c, a = srv.accept()
            except socket.timeout:
                c = None
            now = time.time()
            if now - last >= 1.0:
                refresh()
                last = now
            if c:
                threading.Thread(target=serve_client, args=(c, a), daemon=True).start()
    except KeyboardInterrupt:
        print("\n[EXIT] Ctrl+C")
    finally:
        srv.close()


if __name__ == "__main__":
    main()
