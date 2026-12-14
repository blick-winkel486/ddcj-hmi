# -*- coding: utf-8 -*-
"""
DDCJ-LINUX_V100 —— Linux 侧全部需求的原理图分版本生成器

输出：Eagle .sch（嘉立创 EDA 专业版：文件 -> 导入 -> EAGLE）
用法：python gen_linux_sch.py            # 生成全部版本
      python gen_linux_sch.py v3         # 只生成指定版本

每版 = 底板全量(P1/P3/P4/P5/P6 + JSOM) + 本版摄像头(CSI)电路，独立可阅。
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from board_base import SY, P as P_BASE, N as N_BASE

G = "GND"

# ---------------- 追加符号（摄像头相关） ----------------
SY.update({
    "LDO":    ["VIN", "VOUT", "EN", "GND"],
    "DCDC":   ["VIN", "VOUT", "EN", "FB", "SW", "GND"],
    "CSI24":  ["D0P", "D0N", "D1P", "D1N", "D2P", "D2N", "D3P", "D3N",
               "CLKP", "CLKN",
               "AVDD", "DOVDD", "DVDD", "GND", "GND2",
               "SDA", "SCL", "PWDN", "RESET", "MCLK"],
    "CSI24B": ["D0P", "D0N", "D1P", "D1N", "CLKP", "CLKN",
               "AVDD", "DOVDD", "DVDD", "GND", "GND2",
               "SDA", "SCL", "PWDN", "RESET", "MCLK"],
    "SOMCAM": ["+3V3", "GND",
               "CSI_D0P", "CSI_D0N", "CSI_D1P", "CSI_D1N",
               "CSI_D2P", "CSI_D2N", "CSI_D3P", "CSI_D3N",
               "CSI_CLKP", "CSI_CLKN",
               "CSI_CLK1P", "CSI_CLK1N",   # 2lane+2lane 拆分时第二组时钟（v6 补）
               "CAM_SDA", "CAM_SCL", "CAM_SDA2", "CAM_SCL2",
               "CAM_PWDN", "CAM_RESET", "CAM_PWDN2", "CAM_RESET2",
               "CAM_MCLK", "CAM_MCLK2",
               "EN_AVDD", "EN_DOVDD", "EN_DVDD",
               "EN_AVDD2", "EN_DVDD2"],
    "TVS4":   ["1", "2", "3", "4", "5", "6"],
    # ---- v8 新增符号：音频 / 门禁 / IR 补光 ----
    "ES8388": ["VDD", "GND", "MCLK", "BCLK", "LRCK", "SDIN", "SDOUT",
               "SDA", "SCL", "PDN", "SPKL+", "SPKL-", "SPKR+", "SPKR-",
               "MIC1P", "MIC1N", "VMID"],
    "SPK":   ["+", "-"],
    "MIC":   ["OUT", "VDD", "GND"],
    "NPN":   ["B", "C", "E"],
    "MOS":   ["G", "D", "S"],
    "RLY":   ["COIL1", "COIL2", "COM", "NO", "NC"],
    "LM393": ["VCC", "GND", "IN+", "IN-", "OUT"],
    "TERM2": ["1", "2"],
    "SOMX":  ["+3V3", "+5V", "GND",
              "I2S_BCLK", "I2S_LRCK", "I2S_DOUT", "I2S_DIN", "I2S_MCLK",
              "AUD_SDA", "AUD_SCL", "GPIO_RELAY", "GPIO_IR", "DAY_NIGHT"],
    # ---- v10 新增：隔离 RS485 / 语音播报 ----
    "ISO_DCDC": ["VIN", "GND1", "VOUT", "GND2"],           # B0505S-1W 隔离 5V
    "ISO485":   ["VCC1", "GND1", "TXD", "RXD", "DE",       # 逻辑侧
                 "VCC2", "GND2", "A", "B"],                # 隔离总线侧
    "SOMI2S":   ["+5V", "GND", "I2S_MCLK", "I2S_BCLK", "I2S_LRCK", "I2S_DIN"],
    "I2SAMP":   ["VDD", "GND", "BCLK", "LRCK", "DIN", "SPK+", "SPK-"],
    # ---- v12：第二个网口（独立 MAC/PHY） ----
    "SOMETH2":  ["+3V3", "GND",
                 "ETH2_TXD0", "ETH2_TXD1", "ETH2_TXD2", "ETH2_TXD3",
                 "ETH2_TXCLK", "ETH2_TXEN",
                 "ETH2_RXD0", "ETH2_RXD1", "ETH2_RXD2", "ETH2_RXD3",
                 "ETH2_RXCLK", "ETH2_RXDV"],
})


def mk():
    return [], []


def cam(ver):
    """返回 (parts, nets)：本版摄像头电路"""
    P, N = mk()

    def add(ref, sym, val, pkg):
        P.append((ref, sym, val, pkg))

    def net(name, *pins):
        N.append((name, list(pins)))

    # ---------- 各版公共：SoM 摄像头端口 + CSI 座 ----------
    add("JSOMC", "SOMCAM", "定昌 DC-COY568B", "B2B-80P")
    add("JCAM", "CSI24", "CSI-24P", "FPC-24P")

    # CSI 差分 + 时钟：座子 <-> SoM（v1 直连）
    for a, b in [("D0P", "CSI_D0P"), ("D0N", "CSI_D0N"), ("D1P", "CSI_D1P"),
                 ("D1N", "CSI_D1N"), ("D2P", "CSI_D2P"), ("D2N", "CSI_D2N"),
                 ("D3P", "CSI_D3P"), ("D3N", "CSI_D3N"),
                 ("CLKP", "CSI_CLKP"), ("CLKN", "CSI_CLKN")]:
        net(b, ("JCAM", a), ("JSOMC", b))

    net(G, ("JCAM", "GND"), ("JCAM", "GND2"), ("JSOMC", "GND"))

    # ---------- v1：三路 LDO，最小可用 ----------
    if ver == "v1":
        add("UCA1", "LDO", "2V8/300mA", "SOT23-5")
        add("UCA2", "LDO", "1V8/300mA", "SOT23-5")
        add("UCA3", "LDO", "1V2/300mA", "SOT23-5")
        for pre in ["A", "B", "C"]:
            add("CV%s1" % pre, "C", "10uF", "C0603")
            add("CV%s2" % pre, "C", "100nF", "C0402")
        add("RCSDA", "R", "4.7k", "R0402")
        add("RCSCL", "R", "4.7k", "R0402")
        add("RCK1", "R", "22R", "R0402")
        add("RPDN1", "R", "10k", "R0402")
        add("CRS1", "C", "100nF", "C0402")

        # 三路 LDO：输入 +3V3，EN 上拉（常开），输出供 Camera
        for u, cin, cout, rail, pin in [
                ("UCA1", "CVA1", "CVA2", "AVDD_CAM", "AVDD"),
                ("UCA2", "CVB1", "CVB2", "DOVDD_CAM", "DOVDD"),
                ("UCA3", "CVC1", "CVC2", "DVDD_CAM", "DVDD")]:
            net("+3V3", (u, "VIN"), (cin, "1"))
            net(G, (cin, "2"), (cout, "2"), (u, "GND"))
            net(rail, (u, "VOUT"), (cout, "1"), ("JCAM", pin))
            net("+3V3", (u, "EN"))          # v1：EN 直接上拉，常开

        net("CAM_SDA", ("JSOMC", "CAM_SDA"), ("RCSDA", "1"), ("JCAM", "SDA"))
        net("CAM_SCL", ("JSOMC", "CAM_SCL"), ("RCSCL", "1"), ("JCAM", "SCL"))
        net("+3V3", ("RCSDA", "2"), ("RCSCL", "2"))
        net("CAM_MCLK", ("JSOMC", "CAM_MCLK"), ("RCK1", "1"), ("JCAM", "MCLK"))
        net("CAM_PWDN", ("JSOMC", "CAM_PWDN"), ("RPDN1", "1"), ("JCAM", "PWDN"))
        net(G, ("RPDN1", "2"))
        net("CAM_RESET", ("JSOMC", "CAM_RESET"), ("CRS1", "1"), ("JCAM", "RESET"))
        net(G, ("CRS1", "2"))

    # ---------- v2：修 v1 问题（时序/大电流/ESD/磁珠/电平） ----------
    elif ver == "v2":
        add("UCA1", "LDO", "2V8/300mA", "SOT23-5")
        add("UCA2", "LDO", "1V8/300mA", "SOT23-5")
        add("UCA3", "DCDC", "1V2/1A", "SOT23-6")     # 官方：>100mA 用 DCDC
        add("LCA1", "L", "2.2uH", "IND-SMD")
        add("RFB1", "R", "100k", "R0402")
        add("RFB2", "R", "100k", "R0402")
        add("FBC1", "FB", "600R", "FB0603")           # AVDD 磁珠隔离
        add("DEC1", "TVS4", "ESD-ARRAY", "SOT23-6")   # CSI 差分 ESD
        for pre in ["A", "B", "C"]:
            add("CV%s1" % pre, "C", "10uF", "C0603")
            add("CV%s2" % pre, "C", "100nF", "C0402")
        add("RCSDA", "R", "4.7k", "R0402")
        add("RCSCL", "R", "4.7k", "R0402")
        add("RCK1", "R", "22R", "R0402")
        add("RCK2", "R", "10k", "R0402")             # MCLK 电平匹配分压预留
        add("RPDN1", "R", "10k", "R0402")
        add("CRS1", "C", "100nF", "C0402")

        # LDO 两路（带 EN 由 SoC 控，实现上电时序）
        for u, cin, cout, rail, en, pin in [
                ("UCA1", "CVA1", "CVA2", "AVDD_CAM", "EN_AVDD", "AVDD"),
                ("UCA2", "CVB1", "CVB2", "DOVDD_CAM", "EN_DOVDD", "DOVDD")]:
            net("+3V3", (u, "VIN"), (cin, "1"))
            net(G, (cin, "2"), (cout, "2"), (u, "GND"))
            net(rail, (u, "VOUT"), (cout, "1"))
            net(en, ("JSOMC", en), (u, "EN"))
        # AVDD 经磁珠到座子（官方：AF 若共用必须磁珠隔离，此处统一隔离）
        net("AVDD_CAM_F", ("FBC1", "1"))
        net("AVDD_CAM", ("FBC1", "2"))
        net("AVDD_CAM", ("JCAM", "AVDD"))
        net("DOVDD_CAM", ("JCAM", "DOVDD"))

        # DVDD：DCDC
        net("+3V3", ("UCA3", "VIN"), ("CVC1", "1"))
        net(G, ("CVC1", "2"), ("CVC2", "2"), ("UCA3", "GND"))
        net("SW_DVDD", ("UCA3", "SW"), ("LCA1", "1"))
        net("DVDD_CAM", ("LCA1", "2"), ("CVC2", "1"), ("UCA3", "FB"),
            ("RFB1", "1"), ("JCAM", "DVDD"))
        net(G, ("RFB1", "2"), ("RFB2", "2"))
        net("DVDD_CAM", ("RFB2", "1"))       # FB 分压中点（1:1 -> 依 Vref 调整）
        net("EN_DVDD", ("JSOMC", "EN_DVDD"), ("UCA3", "EN"))

        # 控制 / I2C / MCLK
        net("CAM_SDA", ("JSOMC", "CAM_SDA"), ("RCSDA", "1"), ("JCAM", "SDA"))
        net("CAM_SCL", ("JSOMC", "CAM_SCL"), ("RCSCL", "1"), ("JCAM", "SCL"))
        net("+3V3", ("RCSDA", "2"), ("RCSCL", "2"))
        net("CAM_MCLK", ("JSOMC", "CAM_MCLK"), ("RCK1", "1"))
        net("CAM_MCLK_C", ("RCK1", "2"), ("RCK2", "1"), ("JCAM", "MCLK"))
        net(G, ("RCK2", "2"))
        net("CAM_PWDN", ("JSOMC", "CAM_PWDN"), ("RPDN1", "1"), ("JCAM", "PWDN"))
        net(G, ("RPDN1", "2"))
        net("CAM_RESET", ("JSOMC", "CAM_RESET"), ("CRS1", "1"), ("JCAM", "RESET"))
        net(G, ("CRS1", "2"))

        # ESD 阵列：跨在差分对与地之间（1/4 脚接 IO，2/5 地，3/6 备用）
        net("CSI_D0P", ("DEC1", "1"))
        net("CSI_D0N", ("DEC1", "4"))
        net(G, ("DEC1", "2"), ("DEC1", "5"))

    # ---------- v3：补齐官方强制项（去耦/测试点/第二 I2C/多点地） ----------
    elif ver == "v3":
        add("UCA1", "LDO", "2V8/300mA", "SOT23-5")
        add("UCA2", "LDO", "1V8/300mA", "SOT23-5")
        add("UCA3", "DCDC", "1V2/1A", "SOT23-6")
        add("LCA1", "L", "2.2uH", "IND-SMD")
        add("RFB1", "R", "100k", "R0402")
        add("RFB2", "R", "100k", "R0402")
        add("FBC1", "FB", "600R", "FB0603")
        add("DEC1", "TVS4", "ESD-ARRAY", "SOT23-6")
        # 每轨：输入 10uF+100nF，输出 10uF+100nF（官方"不得删减，靠近座子"）
        for pre in ["A", "B", "C"]:
            add("CV%s1" % pre, "C", "10uF", "C0603")
            add("CV%s2" % pre, "C", "100nF", "C0402")
            add("CV%s3" % pre, "C", "100nF", "C0402")   # 座子侧去耦（官方 14 条）
        add("RCSDA", "R", "4.7k", "R0402")
        add("RCSCL", "R", "4.7k", "R0402")
        add("RCSDA2", "R", "4.7k", "R0402")             # 第二 I2C 总线预留
        add("RCSCL2", "R", "4.7k", "R0402")
        add("RCK1", "R", "22R", "R0402")
        add("RCK2", "R", "10k", "R0402")
        add("RPDN1", "R", "10k", "R0402")
        add("CRS1", "C", "100nF", "C0402")
        add("TPC1", "TP", "AVDD", "TP-1.0")            # 测试点（靠近座子）
        add("TPC2", "TP", "DVDD", "TP-1.0")
        add("TPC3", "TP", "DOVDD", "TP-1.0")
        add("TPC4", "TP", "MCLK", "TP-1.0")

        for u, cin, cout, cout2, rail, en in [
                ("UCA1", "CVA1", "CVA2", "CVA3", "AVDD_CAM", "EN_AVDD"),
                ("UCA2", "CVB1", "CVB2", "CVB3", "DOVDD_CAM", "EN_DOVDD")]:
            net("+3V3", (u, "VIN"), (cin, "1"))
            net(G, (cin, "2"), (cout, "2"), (cout2, "2"), (u, "GND"))
            net(rail, (u, "VOUT"), (cout, "1"), (cout2, "1"))
            net(en, ("JSOMC", en), (u, "EN"))
        net("AVDD_CAM_F", ("FBC1", "1"))
        net("AVDD_CAM", ("FBC1", "2"), ("JCAM", "AVDD"), ("TPC1", "1"))
        net("DOVDD_CAM", ("JCAM", "DOVDD"), ("TPC3", "1"))

        net("+3V3", ("UCA3", "VIN"), ("CVC1", "1"))
        net(G, ("CVC1", "2"), ("CVC2", "2"), ("CVC3", "2"), ("UCA3", "GND"))
        net("SW_DVDD", ("UCA3", "SW"), ("LCA1", "1"))
        net("DVDD_CAM", ("LCA1", "2"), ("CVC2", "1"), ("CVC3", "1"),
            ("UCA3", "FB"), ("RFB1", "1"), ("JCAM", "DVDD"), ("TPC2", "1"))
        net(G, ("RFB1", "2"), ("RFB2", "2"))
        net("DVDD_CAM", ("RFB2", "1"))
        net("EN_DVDD", ("JSOMC", "EN_DVDD"), ("UCA3", "EN"))

        net("CAM_SDA", ("JSOMC", "CAM_SDA"), ("RCSDA", "1"), ("JCAM", "SDA"))
        net("CAM_SCL", ("JSOMC", "CAM_SCL"), ("RCSCL", "1"), ("JCAM", "SCL"))
        net("CAM_SDA2", ("JSOMC", "CAM_SDA2"), ("RCSDA2", "1"))
        net("CAM_SCL2", ("JSOMC", "CAM_SCL2"), ("RCSCL2", "1"))
        net("+3V3", ("RCSDA", "2"), ("RCSCL", "2"), ("RCSDA2", "2"), ("RCSCL2", "2"))
        net("CAM_MCLK", ("JSOMC", "CAM_MCLK"), ("RCK1", "1"))
        net("CAM_MCLK_C", ("RCK1", "2"), ("RCK2", "1"), ("JCAM", "MCLK"), ("TPC4", "1"))
        net(G, ("RCK2", "2"))
        net("CAM_PWDN", ("JSOMC", "CAM_PWDN"), ("RPDN1", "1"), ("JCAM", "PWDN"))
        net(G, ("RPDN1", "2"))
        net("CAM_RESET", ("JSOMC", "CAM_RESET"), ("CRS1", "1"), ("JCAM", "RESET"))
        net(G, ("CRS1", "2"))
        net("CSI_D0P", ("DEC1", "1"))
        net("CSI_D0N", ("DEC1", "4"))
        net(G, ("DEC1", "2"), ("DEC1", "5"))

    # ---------- v4：收敛（AF 预留 + 第二摄电源使能 + 完整 ESD） ----------
    elif ver == "v4":
        add("UCA1", "LDO", "2V8/300mA", "SOT23-5")
        add("UCA2", "LDO", "1V8/300mA", "SOT23-5")
        add("UCA3", "DCDC", "1V2/1A", "SOT23-6")
        add("LCA1", "L", "2.2uH", "IND-SMD")
        add("RFB1", "R", "100k", "R0402")
        add("RFB2", "R", "100k", "R0402")
        add("FBC1", "FB", "600R", "FB0603")
        add("FBC2", "FB", "600R", "FB0603")   # AF 电源磁珠隔离（官方 5 条）
        add("CVAF", "C", "100nF", "C0402")     # AF 去耦预留
        add("DEC1", "TVS4", "ESD-ARRAY", "SOT23-6")
        add("DEC2", "TVS4", "ESD-ARRAY", "SOT23-6")   # 控制信号 ESD
        for pre in ["A", "B", "C"]:
            add("CV%s1" % pre, "C", "10uF", "C0603")
            add("CV%s2" % pre, "C", "100nF", "C0402")
            add("CV%s3" % pre, "C", "100nF", "C0402")
        add("RCSDA", "R", "4.7k", "R0402")
        add("RCSCL", "R", "4.7k", "R0402")
        add("RCSDA2", "R", "4.7k", "R0402")
        add("RCSCL2", "R", "4.7k", "R0402")
        add("RCK1", "R", "22R", "R0402")
        add("RCK2", "R", "10k", "R0402")
        add("RPDN1", "R", "10k", "R0402")
        add("CRS1", "C", "100nF", "C0402")
        add("TPC1", "TP", "AVDD", "TP-1.0")
        add("TPC2", "TP", "DVDD", "TP-1.0")
        add("TPC3", "TP", "DOVDD", "TP-1.0")
        add("TPC4", "TP", "MCLK", "TP-1.0")

        for u, cin, cout, cout2, rail, en in [
                ("UCA1", "CVA1", "CVA2", "CVA3", "AVDD_CAM", "EN_AVDD"),
                ("UCA2", "CVB1", "CVB2", "CVB3", "DOVDD_CAM", "EN_DOVDD")]:
            net("+3V3", (u, "VIN"), (cin, "1"))
            net(G, (cin, "2"), (cout, "2"), (cout2, "2"), (u, "GND"))
            net(rail, (u, "VOUT"), (cout, "1"), (cout2, "1"))
            net(en, ("JSOMC", en), (u, "EN"))
        net("AVDD_CAM_F", ("FBC1", "1"))
        net("AVDD_CAM", ("FBC1", "2"), ("JCAM", "AVDD"), ("TPC1", "1"))
        net("DOVDD_CAM", ("JCAM", "DOVDD"), ("TPC3", "1"))
        # AF 预留：与 AVDD 共用但磁珠隔离
        net("AF_2V8", ("FBC2", "1"), ("CVAF", "1"))
        net("AVDD_CAM", ("FBC2", "2"))
        net(G, ("CVAF", "2"))

        net("+3V3", ("UCA3", "VIN"), ("CVC1", "1"))
        net(G, ("CVC1", "2"), ("CVC2", "2"), ("CVC3", "2"), ("UCA3", "GND"))
        net("SW_DVDD", ("UCA3", "SW"), ("LCA1", "1"))
        net("DVDD_CAM", ("LCA1", "2"), ("CVC2", "1"), ("CVC3", "1"),
            ("UCA3", "FB"), ("RFB1", "1"), ("JCAM", "DVDD"), ("TPC2", "1"))
        net(G, ("RFB1", "2"), ("RFB2", "2"))
        net("DVDD_CAM", ("RFB2", "1"))
        net("EN_DVDD", ("JSOMC", "EN_DVDD"), ("UCA3", "EN"))

        net("CAM_SDA", ("JSOMC", "CAM_SDA"), ("RCSDA", "1"), ("JCAM", "SDA"))
        net("CAM_SCL", ("JSOMC", "CAM_SCL"), ("RCSCL", "1"), ("JCAM", "SCL"))
        net("CAM_SDA2", ("JSOMC", "CAM_SDA2"), ("RCSDA2", "1"))
        net("CAM_SCL2", ("JSOMC", "CAM_SCL2"), ("RCSCL2", "1"))
        net("+3V3", ("RCSDA", "2"), ("RCSCL", "2"), ("RCSDA2", "2"), ("RCSCL2", "2"))
        net("CAM_MCLK", ("JSOMC", "CAM_MCLK"), ("RCK1", "1"))
        net("CAM_MCLK_C", ("RCK1", "2"), ("RCK2", "1"), ("JCAM", "MCLK"), ("TPC4", "1"))
        net(G, ("RCK2", "2"))
        net("CAM_PWDN", ("JSOMC", "CAM_PWDN"), ("RPDN1", "1"), ("JCAM", "PWDN"))
        net(G, ("RPDN1", "2"))
        net("CAM_RESET", ("JSOMC", "CAM_RESET"), ("CRS1", "1"), ("JCAM", "RESET"))
        net(G, ("CRS1", "2"))
        net("CSI_D0P", ("DEC1", "1"))
        net("CSI_D0N", ("DEC1", "4"))
        net(G, ("DEC1", "2"), ("DEC1", "5"))
        # 控制信号 ESD（SDA/SCL/PWDN/RESET）
        net("CAM_SDA", ("DEC2", "1"))
        net("CAM_SCL", ("DEC2", "4"))
        net(G, ("DEC2", "2"), ("DEC2", "5"))

    # ---------- v5：扩展（双摄：4lane 拆 2lane+2lane） ----------
    elif ver == "v5":
        add("UCA1", "LDO", "2V8/300mA", "SOT23-5")
        add("UCA2", "LDO", "1V8/300mA", "SOT23-5")
        add("UCA3", "DCDC", "1V2/1A", "SOT23-6")
        add("UCA4", "DCDC", "1V2/1A", "SOT23-6")     # 第二摄 DVDD
        add("LCA1", "L", "2.2uH", "IND-SMD")
        add("LCA2", "L", "2.2uH", "IND-SMD")
        add("RFB1", "R", "100k", "R0402")
        add("RFB2", "R", "100k", "R0402")
        add("RFB3", "R", "100k", "R0402")
        add("RFB4", "R", "100k", "R0402")
        add("FBC1", "FB", "600R", "FB0603")
        add("FBC2", "FB", "600R", "FB0603")
        add("CVAF", "C", "100nF", "C0402")
        add("DEC1", "TVS4", "ESD-ARRAY", "SOT23-6")
        add("DEC2", "TVS4", "ESD-ARRAY", "SOT23-6")
        for pre in ["A", "B", "C", "D"]:
            add("CV%s1" % pre, "C", "10uF", "C0603")
            add("CV%s2" % pre, "C", "100nF", "C0402")
            add("CV%s3" % pre, "C", "100nF", "C0402")
        add("RCSDA", "R", "4.7k", "R0402")
        add("RCSCL", "R", "4.7k", "R0402")
        add("RCSDA2", "R", "4.7k", "R0402")
        add("RCSCL2", "R", "4.7k", "R0402")
        add("RCK1", "R", "22R", "R0402")
        add("RCK2", "R", "10k", "R0402")
        add("RCK3", "R", "22R", "R0402")
        add("RCK4", "R", "10k", "R0402")
        add("RPDN1", "R", "10k", "R0402")
        add("RPDN2", "R", "10k", "R0402")
        add("CRS1", "C", "100nF", "C0402")
        add("CRS2", "C", "100nF", "C0402")
        add("TPC1", "TP", "AVDD", "TP-1.0")
        add("TPC2", "TP", "DVDD", "TP-1.0")
        add("TPC3", "TP", "DOVDD", "TP-1.0")
        add("TPC4", "TP", "MCLK", "TP-1.0")

        # 第一摄电源（AVDD/DOVDD/DVDD）
        for u, cin, cout, cout2, rail, en in [
                ("UCA1", "CVA1", "CVA2", "CVA3", "AVDD_CAM", "EN_AVDD"),
                ("UCA2", "CVB1", "CVB2", "CVB3", "DOVDD_CAM", "EN_DOVDD")]:
            net("+3V3", (u, "VIN"), (cin, "1"))
            net(G, (cin, "2"), (cout, "2"), (cout2, "2"), (u, "GND"))
            net(rail, (u, "VOUT"), (cout, "1"), (cout2, "1"))
            net(en, ("JSOMC", en), (u, "EN"))
        net("AVDD_CAM_F", ("FBC1", "1"))
        net("AVDD_CAM", ("FBC1", "2"), ("JCAM", "AVDD"), ("TPC1", "1"))
        net("DOVDD_CAM", ("JCAM", "DOVDD"), ("TPC3", "1"))
        net("AF_2V8", ("FBC2", "1"), ("CVAF", "1"))
        net("AVDD_CAM", ("FBC2", "2"))
        net(G, ("CVAF", "2"))

        # DVDD（第一摄）
        net("+3V3", ("UCA3", "VIN"), ("CVC1", "1"))
        net(G, ("CVC1", "2"), ("CVC2", "2"), ("CVC3", "2"), ("UCA3", "GND"))
        net("SW_DVDD", ("UCA3", "SW"), ("LCA1", "1"))
        net("DVDD_CAM", ("LCA1", "2"), ("CVC2", "1"), ("CVC3", "1"),
            ("UCA3", "FB"), ("RFB1", "1"), ("JCAM", "DVDD"), ("TPC2", "1"))
        net(G, ("RFB1", "2"), ("RFB2", "2"))
        net("DVDD_CAM", ("RFB2", "1"))
        net("EN_DVDD", ("JSOMC", "EN_DVDD"), ("UCA3", "EN"))

        # 第二摄（2lane）：独立 DVDD2，AVDD/DOVDD 可共用（官方 4 条：可分开或合并）
        add("JCAM2", "CSI24B", "CSI2-2lane", "FPC-24P")
        net("AVDD_CAM", ("JCAM2", "AVDD"))
        net("DOVDD_CAM", ("JCAM2", "DOVDD"))
        net("+3V3", ("UCA4", "VIN"), ("CVD1", "1"))
        net(G, ("CVD1", "2"), ("CVD2", "2"), ("CVD3", "2"), ("UCA4", "GND"))
        net("SW_DVDD2", ("UCA4", "SW"), ("LCA2", "1"))
        net("DVDD_CAM2", ("LCA2", "2"), ("CVD2", "1"), ("CVD3", "1"),
            ("UCA4", "FB"), ("RFB3", "1"), ("JCAM2", "DVDD"))
        net(G, ("RFB3", "2"), ("RFB4", "2"))
        net("DVDD_CAM2", ("RFB4", "1"))
        net("EN_DVDD2", ("JSOMC", "EN_DVDD2"), ("UCA4", "EN"))
        net(G, ("JCAM2", "GND"), ("JCAM2", "GND2"))
        # 第二摄数据：用 D2/D3 lane + CLK1（官方 2lane+2lane 拆分）
        net("CSI_D2P", ("JCAM2", "D0P"))
        net("CSI_D2N", ("JCAM2", "D0N"))
        net("CSI_D3P", ("JCAM2", "D1P"))
        net("CSI_D3N", ("JCAM2", "D1N"))
        net("CSI_CLK1P", ("JCAM2", "CLKP"))
        net("CSI_CLK1N", ("JCAM2", "CLKN"))

        # 控制：双 I2C 总线 + 各自 PWDN/RESET/MCLK
        net("CAM_SDA", ("JSOMC", "CAM_SDA"), ("RCSDA", "1"), ("JCAM", "SDA"))
        net("CAM_SCL", ("JSOMC", "CAM_SCL"), ("RCSCL", "1"), ("JCAM", "SCL"))
        net("CAM_SDA2", ("JSOMC", "CAM_SDA2"), ("RCSDA2", "1"), ("JCAM2", "SDA"))
        net("CAM_SCL2", ("JSOMC", "CAM_SCL2"), ("RCSCL2", "1"), ("JCAM2", "SCL"))
        net("+3V3", ("RCSDA", "2"), ("RCSCL", "2"), ("RCSDA2", "2"), ("RCSCL2", "2"))
        net("CAM_MCLK", ("JSOMC", "CAM_MCLK"), ("RCK1", "1"))
        net("CAM_MCLK_C", ("RCK1", "2"), ("RCK2", "1"), ("JCAM", "MCLK"), ("TPC4", "1"))
        net(G, ("RCK2", "2"))
        net("CAM_MCLK2", ("JSOMC", "CAM_MCLK2"), ("RCK3", "1"))
        net("CAM_MCLK2_C", ("RCK3", "2"), ("RCK4", "1"), ("JCAM2", "MCLK"))
        net(G, ("RCK4", "2"))
        net("CAM_PWDN", ("JSOMC", "CAM_PWDN"), ("RPDN1", "1"), ("JCAM", "PWDN"))
        net(G, ("RPDN1", "2"))
        net("CAM_PWDN2", ("JSOMC", "CAM_PWDN2"), ("RPDN2", "1"), ("JCAM2", "PWDN"))
        net(G, ("RPDN2", "2"))
        net("CAM_RESET", ("JSOMC", "CAM_RESET"), ("CRS1", "1"), ("JCAM", "RESET"))
        net(G, ("CRS1", "2"))
        net("CAM_RESET2", ("JSOMC", "CAM_RESET2"), ("CRS2", "1"), ("JCAM2", "RESET"))
        net(G, ("CRS2", "2"))
        net("CSI_D0P", ("DEC1", "1"))
        net("CSI_D0N", ("DEC1", "4"))
        net(G, ("DEC1", "2"), ("DEC1", "5"))
        net("CAM_SDA", ("DEC2", "1"))
        net("CAM_SCL", ("DEC2", "4"))
        net(G, ("DEC2", "2"), ("DEC2", "5"))

    # ---------- v6：收敛版（修 v5 遗留 + 增强） ----------
    elif ver in ("v6", "v7"):
        P, N = cam("v5")          # 复用 v5，再打补丁

        def add2(ref, sym, val, pkg):
            P.append((ref, sym, val, pkg))

        def patch(name, *pins):
            for i, (nm, ps) in enumerate(N):
                if nm == name:
                    N[i] = (nm, ps + list(pins))
                    return
            N.append((name, list(pins)))

        # 【v5 遗留修复 1】第二摄时钟 CLK1 未接 SoC -> 悬空
        patch("CSI_CLK1P", ("JSOMC", "CSI_CLK1P"))
        patch("CSI_CLK1N", ("JSOMC", "CSI_CLK1N"))

        # 【v5 遗留修复 2】ESD 只覆盖 lane0，补齐 lane2/3（第二摄）
        add2("DEC3", "TVS4", "ESD-ARRAY", "SOT23-6")
        patch("CSI_D2P", ("DEC3", "1"))
        patch("CSI_D2N", ("DEC3", "4"))
        patch(G, ("DEC3", "2"), ("DEC3", "5"))

        # 【v5 遗留修复 3】MCLK 电平匹配：明确为可配置分压（RCK2/RCK4 为下拉位）
        #   若 SoC CAM_CLK IO 域 = 3.3V 而 Camera DOVDD = 1.8V，需贴分压；
        #   若 IO 域 = 1.8V 则 RCK2/RCK4 不贴（DNP）。已在 v2+ 预留，此处仅补说明性器件
        add2("RMCLK_PU1", "R", "DNP-4.7k", "R0402")
        add2("RMCLK_PU2", "R", "DNP-4.7k", "R0402")
        # 预留上拉：若 SoC CAM_CLK IO 域低于 Camera DOVDD，贴此电阻上拉到 Camera IO 电平
        patch("CAM_MCLK_C", ("RMCLK_PU1", "1"))
        patch("DOVDD_CAM", ("RMCLK_PU1", "2"))
        patch("CAM_MCLK2_C", ("RMCLK_PU2", "1"))
        patch("DOVDD_CAM", ("RMCLK_PU2", "2"))

        if ver == "v7":
            # ---------- 扩展：供电优化 + 可靠性防护 ----------
            # 1) 硬件默认上电时序（不依赖软件）：EN 经 RC 延时，AVDD -> DOVDD -> DVDD
            #    注：RC 同时兼作 DCDC 软启动，不再单列 SS 电容（保持简洁）
            add2("REN_A", "R", "100k", "R0402")
            add2("CEN_A", "C", "100nF", "C0402")
            add2("REN_B", "R", "100k", "R0402")
            add2("CEN_B", "C", "100nF", "C0402")
            add2("REN_C", "R", "100k", "R0402")
            add2("CEN_C", "C", "100nF", "C0402")
            # 3) 摄像头电源输入侧 TVS（防浪涌）
            add2("DCAM_TVS", "D", "SMAJ3V3A", "SMA")
            # 4) 座子屏蔽地（FPC 屏蔽层）
            add2("RSH1", "R", "0R", "R0603")
            add2("RSH2", "R", "0R", "R0603")

            for en, r, c in [("EN_AVDD", "REN_A", "CEN_A"),
                             ("EN_DOVDD", "REN_B", "CEN_B"),
                             ("EN_DVDD", "REN_C", "CEN_C")]:
                patch(en, (r, "1"))
                patch(G, (r, "2"), (c, "2"))
            patch("EN_AVDD", ("CEN_A", "1"))
            patch("EN_DOVDD", ("CEN_B", "1"))
            patch("EN_DVDD", ("CEN_C", "1"))
            patch("+3V3", ("DCAM_TVS", "K"))
            patch(G, ("DCAM_TVS", "A"))
            patch(G, ("RSH1", "2"), ("RSH2", "2"))
            patch("SHIELD_CAM", ("RSH1", "1"), ("RSH2", "1"))

    # ---------- v8：AI + 门禁扩展（基于 v7 双摄收敛 + 音频/继电器/IR） ----------
    elif ver == "v8":
        P, N = cam("v7")          # 复用 v7 双摄收敛版
        def add2(ref, sym, val, pkg):
            P.append((ref, sym, val, pkg))
        def patch(name, *pins):
            for i, (nm, ps) in enumerate(N):
                if nm == name:
                    N[i] = (nm, ps + list(pins))
                    return
            N.append((name, list(pins)))

        # SoM 扩展端口（音频 I2S + 门禁/IR GPIO + 光敏 GPIO）
        add2("JSOMX", "SOMX", "定昌 DC-COY568B", "B2B-80P")

        # ===== 音频：ES8388（Codec+Class-D 0.5W 单电源 3.3V）+ 扬声器 + MEMS 咪头 =====
        add2("UAD", "ES8388", "ES8388S", "QFN28")
        add2("CAD1", "C", "100nF", "C0402")
        add2("CAD2", "C", "100nF", "C0402")
        add2("CAD3", "C", "10uF", "C0603")
        add2("RAD_SDA", "R", "4.7k", "R0402")
        add2("RAD_SCL", "R", "4.7k", "R0402")
        add2("RAD_PDN", "R", "10k", "R0402")
        add2("SPK", "SPK", "8R/0.5W", "SPK-20MM")
        add2("MIC", "MIC", "MEMS", "MIC-SMD")
        add2("CAD_R1", "C", "10nF", "C0402")
        add2("CAD_R2", "R", "10k", "R0402")
        add2("CAD_MIC", "C", "1uF", "C0402")
        add2("CAD_VMID", "C", "2.2uF", "C0402")   # ES8388 VMID 基准
        add2("CMIC", "C", "100nF", "C0402")        # 咪头电源去耦

        net("I2S_BCLK", ("JSOMX", "I2S_BCLK"), ("UAD", "BCLK"))
        net("I2S_LRCK", ("JSOMX", "I2S_LRCK"), ("UAD", "LRCK"))
        net("I2S_DOUT", ("JSOMX", "I2S_DOUT"), ("UAD", "SDIN"))   # SoC -> Codec(播放)
        net("I2S_DIN", ("JSOMX", "I2S_DIN"), ("UAD", "SDOUT"))    # Codec -> SoC(录音)
        net("I2S_MCLK", ("JSOMX", "I2S_MCLK"), ("UAD", "MCLK"))
        net("AUD_SDA", ("JSOMX", "AUD_SDA"), ("RAD_SDA", "1"), ("UAD", "SDA"))
        net("AUD_SCL", ("JSOMX", "AUD_SCL"), ("RAD_SCL", "1"), ("UAD", "SCL"))
        net("+3V3", ("RAD_SDA", "2"), ("RAD_SCL", "2"))
        net("PDN_AUD", ("RAD_PDN", "2"), ("UAD", "PDN"))
        net("+3V3", ("RAD_PDN", "1"))
        net("+3V3", ("UAD", "VDD"), ("CAD1", "1"), ("CAD2", "1"), ("CAD3", "1"),
            ("MIC", "VDD"), ("CMIC", "1"))
        net(G, ("CAD1", "2"), ("CAD2", "2"), ("CAD3", "2"), ("UAD", "GND"),
            ("MIC", "GND"), ("CMIC", "2"))
        net("VMID_AUD", ("UAD", "VMID"), ("CAD_VMID", "1"))
        net(G, ("CAD_VMID", "2"))
        net("SPK_LP", ("UAD", "SPKL+"), ("SPK", "+"))
        net("SPK_LN", ("UAD", "SPKL-"), ("SPK", "-"))
        net("SPK_RP", ("UAD", "SPKR+"), ("CAD_R1", "1"))
        net("SPK_RN", ("UAD", "SPKR-"), ("CAD_R2", "1"))
        net(G, ("CAD_R1", "2"), ("CAD_R2", "2"))
        net("MIC_OUT", ("MIC", "OUT"), ("CAD_MIC", "1"))
        net("MIC_IN", ("CAD_MIC", "2"), ("UAD", "MIC1P"))
        net(G, ("UAD", "MIC1N"))

        # ===== 门禁执行：GPIO -> NPN -> 继电器 + 反峰二极管 + 端子 =====
        add2("QRL", "NPN", "MMBT3904", "SOT23")
        add2("RRL_B", "R", "1k", "R0402")
        add2("RRL_PD", "R", "10k", "R0402")        # 基极下拉：复位默认失电(门锁定，fail-safe)
        add2("RLY1", "RLY", "5V/1A", "REL-TH")
        add2("DRL", "D", "1N4148", "SOD123")
        add2("JRLY", "TERM2", "LOCK", "TERM-2P")
        add2("RRL_LED", "R", "1k", "R0603")
        add2("LEDRL", "LED", "GREEN", "LED0603")
        net("GPIO_RELAY", ("JSOMX", "GPIO_RELAY"), ("RRL_B", "1"))
        net(G, ("RRL_B", "2"), ("QRL", "B"), ("RRL_PD", "1"))
        net(G, ("RRL_PD", "2"))
        net("RLY_DRV", ("QRL", "C"), ("DRL", "A"), ("RLY1", "COIL1"))
        net("+5V", ("RLY1", "COIL2"), ("DRL", "K"))     # 反峰二极管：阴极接 +5V
        net(G, ("QRL", "E"))
        net("RLY_COM", ("RLY1", "COM"), ("JRLY", "1"))
        net("RLY_NO", ("RLY1", "NO"), ("JRLY", "2"))
        net("+5V", ("RRL_LED", "1"))
        net("LED_RL", ("RRL_LED", "2"), ("LEDRL", "A"))
        net(G, ("LEDRL", "K"))

        # ===== IR 补光：GPIO -> MOSFET -> 3×IR850 串 + 限流；光敏 -> 比较器 -> DAY_NIGHT =====
        add2("QIR", "MOS", "AO3400", "SOT23")
        add2("RIR_G", "R", "1k", "R0402")
        add2("RIR_PD", "R", "10k", "R0402")
        add2("RIL", "R", "8R2", "R0805")
        add2("DIR1", "LED", "IR850", "LED5MM")
        add2("DIR2", "LED", "IR850", "LED5MM")
        add2("DIR3", "LED", "IR850", "LED5MM")
        add2("UCMP", "LM393", "LM393", "SOT23-5")
        add2("CCMP", "C", "100nF", "C0402")        # 比较器电源去耦
        add2("RCMP_H", "R", "1M", "R0402")          # 迟滞反馈
        add2("RLDR", "R", "CDS", "R1206")
        add2("RLDG", "R", "10k", "R0603")
        add2("RREF1", "R", "10k", "R0603")
        add2("RREF2", "R", "10k", "R0603")
        add2("RCMP_PU", "R", "10k", "R0402")
        net("GPIO_IR", ("JSOMX", "GPIO_IR"), ("RIR_G", "1"))
        net(G, ("RIR_G", "2"), ("QIR", "G"), ("RIR_PD", "1"))
        net(G, ("RIR_PD", "2"))
        net("IR_CATH", ("QIR", "D"), ("RIL", "1"))
        net(G, ("QIR", "S"))
        net("+5V", ("DIR1", "A"))
        net("IR_LED1", ("DIR1", "K"), ("DIR2", "A"))
        net("IR_LED2", ("DIR2", "K"), ("DIR3", "A"))
        net("IR_LED3", ("DIR3", "K"), ("RIL", "2"))
        # 光敏分压 + 比较器（暗->OUT 低，亮->OUT 高 = DAY_NIGHT）
        net("+3V3", ("RLDR", "1"))
        net("LDR_MID", ("RLDR", "2"), ("RLDG", "1"), ("UCMP", "IN+"))
        net(G, ("RLDG", "2"))
        net("+3V3", ("RREF1", "1"))
        net("REF_MID", ("RREF1", "2"), ("RREF2", "1"), ("UCMP", "IN-"))
        net(G, ("RREF2", "2"))
        net("DAY_NIGHT", ("UCMP", "OUT"), ("RCMP_PU", "1"), ("JSOMX", "DAY_NIGHT"),
            ("RCMP_H", "1"))
        net("LDR_MID", ("RCMP_H", "2"))
        net("+3V3", ("UCMP", "VCC"), ("CCMP", "1"))
        net(G, ("CCMP", "2"), ("UCMP", "GND"))
        net("+3V3", ("RCMP_PU", "2"))

    # ---------- v9：修正双摄 lane 分配（2+2 拆分，修 v8 的 D2/D3 冲突） ----------
    elif ver == "v9":
        P, N = cam("v8")          # 复用 v8 全功能

        def drop(net_name, *pins):
            for i, (nm, ps) in enumerate(N):
                if nm == net_name:
                    N[i] = (nm, [p for p in ps if p not in pins])
                    return

        # 【v8 真缺陷修复】v8 中 cam0(JCAM) 被接到 4 lane(D0~D3)，但与 cam1(JCAM2) 共用
        # D2/D3 形成电气冲突：两个摄像头同时驱动同一对差分线，无法双摄同采。
        # 正确 2+2 拆分：cam0 用 D0/D1+CLK0；cam1 用 D2/D3+CLK1（D2/D3 归 cam1 独占）。
        # 此处把 JCAM 的 D2/D3 从 CSI_D2/CSI_D3 网络剥离，使其转为 NC；
        # JSOMC(CSI_D2/D3) 与 DEC3(ESD)、JCAM2 的连接保持，cam1 独占 D2/D3。
        for s in ["CSI_D2P", "CSI_D2N", "CSI_D3P", "CSI_D3N"]:
            drop(s, ("JCAM", "D2P"), ("JCAM", "D2N"),
                     ("JCAM", "D3P"), ("JCAM", "D3N"))

    # ---------- v10：真实基本版（回归 01/02 原始需求） ----------
    # 单 CSI 预留 + 隔离 RS485 + 语音播报（可选）+ 显示/触控/网口/电源
    # 去掉：双摄、继电器门禁、IR 补光、ES8388 编解码
    elif ver == "v10":
        P, N = cam("v4")          # 单摄 4-lane + AF 磁珠预留

        # ===== 语音播报（Linux 侧可选；主板 SU-03T 已有语音，可 DNP） =====
        # I2S 数字功放：SoM I2S -> NS4168 -> 8Ω/3W 喇叭
        add("JSOMI2S", "SOMI2S", "定昌 DC-COY568B", "B2B-80P")
        add("UAMP", "I2SAMP", "NS4168", "SOP-8")
        add("CAMP1", "C", "10uF", "C0603")
        add("CAMP2", "C", "100nF", "C0402")
        add("CAMP3", "C", "100nF", "C0402")
        add("SPK1", "SPK", "8R/3W", "SPK-20MM")
        net("I2S_BCLK", ("JSOMI2S", "I2S_BCLK"), ("UAMP", "BCLK"))
        net("I2S_LRCK", ("JSOMI2S", "I2S_LRCK"), ("UAMP", "LRCK"))
        net("I2S_DIN", ("JSOMI2S", "I2S_DIN"), ("UAMP", "DIN"))
        net("+5V", ("UAMP", "VDD"), ("CAMP1", "1"), ("CAMP2", "1"), ("CAMP3", "1"))
        net(G, ("UAMP", "GND"), ("CAMP1", "2"), ("CAMP2", "2"), ("CAMP3", "2"))
        net("SPK_P", ("UAMP", "SPK+"), ("SPK1", "+"))
        net("SPK_N", ("UAMP", "SPK-"), ("SPK1", "-"))

        # ===== 隔离 RS485（原始需求 02 §4.2：隔离 RS485 接 LCD_485） =====
        # 逻辑侧 5V <- 板内 +5V；总线侧 5V_ISO <- B0505S-1W；ADM2483 隔离收发
        add("U485", "ISO485", "ADM2483", "SOIC-16")
        add("P485", "ISO_DCDC", "B0505S-1W", "SIP-4")
        add("C485A", "C", "10uF", "C0603")
        add("C485B", "C", "100nF", "C0402")
        add("C485C", "C", "10uF", "C0603")
        add("C485D", "C", "100nF", "C0402")
        add("T485", "TVS3", "SM712", "SOT23-3")

        net("485_TX", ("JSOM", "485_TX"), ("U485", "TXD"))
        net("485_RX", ("JSOM", "485_RX"), ("U485", "RXD"))
        net("485_DE", ("JSOM", "485_DE"), ("U485", "DE"))   # DE 与 /RE 短接（见文档）
        net("+5V", ("U485", "VCC1"), ("P485", "VIN"), ("C485A", "1"), ("C485B", "1"))
        net(G, ("U485", "GND1"), ("P485", "GND1"), ("C485A", "2"), ("C485B", "2"))
        net("+5V_ISO", ("P485", "VOUT"), ("U485", "VCC2"), ("C485C", "1"), ("C485D", "1"))
        net("ISO_GND", ("P485", "GND2"), ("U485", "GND2"), ("C485C", "2"),
            ("C485D", "2"), ("T485", "2"))
        net("LCD_485+", ("JH2", "485+"), ("U485", "A"), ("T485", "1"))
        net("LCD_485-", ("JH2", "485-"), ("U485", "B"), ("T485", "3"))

    # ---------- v11：AI 版（本期确定做 AI，SoM 换 定昌 DC-COY568B） ----------
    elif ver == "v11":
        P, N = cam("v10")         # 电气连接与 v10 一致；仅 SoM 型号换成 AI 版

    # ---------- v12：双网口版（第二网口直连上位机/站内网络） ----------
    elif ver == "v12":
        P, N = cam("v10")          # 单 CSI + 隔离 RS485 + 语音
        # ===== 第二网口：独立 RGMII → U9 RTL8211F → JRJ2 =====
        add("JSOM2", "SOMETH2", "定昌 DC-COY568B", "B2B-80P")
        add("U9", "PHY", "RTL8211F", "QFN40")
        add("Y2", "XTAL", "25MHz", "XTAL-3225")
        add("CY3", "C", "CL", "C0603")
        add("CY4", "C", "CL", "C0603")
        add("CD3", "C", "100nF", "C0402")
        add("CD4", "C", "10uF", "C0603")
        add("JRJ2", "J_RJ45", "RJ45-MAG-2", "RJ45-TH")

        tx = [("TXD0", "RTX20"), ("TXD1", "RTX21"), ("TXD2", "RTX22"),
              ("TXD3", "RTX23"), ("TXCLK", "RTX2C"), ("TXEN", "RTX2E")]
        rx = [("RXD0", "RRX20"), ("RXD1", "RRX21"), ("RXD2", "RRX22"),
              ("RXD3", "RRX23"), ("RXCLK", "RRX2C"), ("RXDV", "RRX2D")]
        for _, r in tx + rx:
            add(r, "R", "22R", "R0402")
        for i in range(5, 9):
            add("RB%d" % i, "R", "75R", "R0805")
        add("CBS2", "C", "1nF-2kV", "C0805")

        # RGMII TX/RX：SoC —22Ω— PHY
        for p, r in tx:
            net("ETH2_" + p, ("JSOM2", "ETH2_" + p), (r, "1"))
            net("ETH2_" + p + "_P", (r, "2"), ("U9", p))
        for p, r in rx:
            net("ETH2_" + p, ("JSOM2", "ETH2_" + p), (r, "1"))
            net("ETH2_" + p + "_P", (r, "2"), ("U9", p))

        # 时钟 / 电源 / 复位（MDC/MDIO/RST 与 PHY1 共用，靠 PHY 地址区分）
        net("XI2", ("U9", "XI"), ("Y2", "1"), ("CY3", "1"))
        net("XO2", ("U9", "XO"), ("Y2", "2"), ("CY4", "1"))
        net(G, ("CY3", "2"), ("CY4", "2"), ("CD3", "2"), ("CD4", "2"), ("U9", "GND"))
        net("+3V3", ("U9", "VDD"), ("CD3", "1"), ("CD4", "1"))

        # MDI 差分 + Bob Smith 终端
        for i in range(4):
            net("MDI2%dP" % i, ("U9", "MDI%dP" % i), ("JRJ2", "MDI%dP" % i))
            net("MDI2%dN" % i, ("U9", "MDI%dN" % i), ("JRJ2", "MDI%dN" % i))
        net("CT2", ("JRJ2", "CT"), ("RB5", "1"), ("RB6", "1"),
            ("RB7", "1"), ("RB8", "1"))
        net("CHASSIS2", ("RB5", "2"), ("RB6", "2"), ("RB7", "2"),
            ("RB8", "2"), ("CBS2", "1"))
        net("PGND2", ("CBS2", "2"), ("JRJ2", "SHIELD"))

    # ---------- v13：通用底板（选型未定，只画公共电路） ----------
    elif ver == "v13":
        # 复用 v12 全量电路，随后由 strip_for_v13() 摘掉选型相关器件。
        # 这样做的意义：v13 不是"另画一套"，而是"v12 减去决策依赖项"，
        # 选型一旦定了（3562J / 3568J），把对应器件加回来就是终版，不会跑偏。
        P, N = cam("v12")

    else:
        raise SystemExit("未知版本: %s" % ver)

    return P, N


# ---------------- Eagle XML 生成 ----------------
def fix_eth_series(N):
    """修正底板以太网串阻被短路的问题，并让 PHY2 共用 MDC/MDIO/RST。

    底板原网表把 SoC、串阻 pin1、PHY 放在同一网上（串阻被旁路）。
    这里把 PHY 从原网剥离，另建 *_P 网：串阻另一端 -> PHY。
    """
    tx = [("TXD0", "RTX0"), ("TXD1", "RTX1"), ("TXD2", "RTX2"),
          ("TXD3", "RTX3"), ("TXCLK", "RTXC"), ("TXEN", "RTXE")]
    rx = [("RXD0", "RRX0"), ("RXD1", "RRX1"), ("RXD2", "RRX2"),
          ("RXD3", "RRX3"), ("RXCLK", "RRXC"), ("RXDV", "RRXD")]
    out = []
    for nm, ps in N:
        if nm.startswith("ETH_TXD") or nm.startswith("ETH_RXD"):
            ps = [p for p in ps if p[0] != "U5"]
        out.append((nm, ps))
    for p, r in tx:
        out.append(("ETH_" + p + "_P", [(r, "2"), ("U5", p)]))
    for p, r in rx:
        out.append(("ETH_" + p + "_P", [(r, "1"), ("U5", p)]))
    # PHY2 共用 MDC / MDIO / 复位
    share = {"ETH_MDC": ("U9", "MDC"), "ETH_MDIO": ("U9", "MDIO"),
             "ETH_RSTN": ("U9", "RST")}
    for i, (nm, ps) in enumerate(out):
        if nm in share:
            out[i] = (nm, ps + [share[nm]])
    return out


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def emit(SY, P, N, out_path, libdesc):
    sym_xml = []
    for name, pins in SY.items():
        n = len(pins)
        top = n * 2.54 / 2
        b = ['<symbol name="%s" descr="%s">' % (name, esc(name))]
        b.append('<rectangle x1="-2.54" y1="%.4f" x2="2.54" y2="%.4f" layer="94"/>' % (-top, top))
        for i, p in enumerate(pins):
            y = top - 2.54 * (i + 0.5)
            b.append('<pin name="%s" x="-5.08" y="%.4f" visible="pin" length="short" '
                     'direction="pas" rot="R180"/>' % (esc(p), y))
        b.append('<text x="-2.54" y="%.4f" size="1.27" layer="95" ratio="10" '
                 'rot="R180">&gt;NAME</text>' % (top + 1.27))
        b.append('<text x="-2.54" y="%.4f" size="1.27" layer="96" ratio="10" '
                 'rot="R180">&gt;VALUE</text>' % (-top - 1.27))
        b.append("</symbol>")
        sym_xml.append("\n".join(b))

    def prefix_of(name):
        letters = "".join(ch for ch in name if ch.isalpha())
        return (letters[:2] or "U").upper()

    # 占位封装：焊盘名必须与 <connect pad="..."> 一一对应，否则 Eagle/嘉立创 直接拒收
    pkg_xml = []
    for name, pins in SY.items():
        pads = []
        for i in range(1, len(pins) + 1):
            pads.append('<smd name="%d" x="%.2f" y="0" dx="0.6" dy="0.6" layer="1"/>'
                        % (i, (i - 1) * 1.0))
        pkg_xml.append('<package name="%s">%s</package>' % (esc(name), "".join(pads)))

    # Eagle 官方结构：<deviceset> 内必须先 <gates> 再 <devices><device/></devices>
    ds_xml = []
    for name, pins in SY.items():
        d = ['<deviceset name="%s" prefix="%s" uservalue="yes">' % (esc(name), prefix_of(name))]
        d.append("<gates>")
        d.append('<gate name="G$1" symbol="%s" x="0" y="0"/>' % esc(name))
        d.append("</gates>")
        d.append("<devices>")
        d.append('<device name="" package="%s">' % esc(name))
        d.append("<connects>")
        for i, p in enumerate(pins, 1):
            d.append('<connect gate="G$1" pin="%s" pad="%d"/>' % (esc(p), i))
        d.append("</connects>")
        d.append("<technologies/>")
        d.append("</device>")
        d.append("</devices>")
        d.append("</deviceset>")
        ds_xml.append("\n".join(d))

    parts_xml = ['<part name="%s" library="ddcj" deviceset="%s" device="" value="%s" '
                 'technology=""/>' % (esc(r), s, esc(v)) for r, s, v, _ in P]
    inst_xml = []
    for i, (ref, _s, _v, _p) in enumerate(P):
        col, row = i % 10, i // 10
        inst_xml.append('<instance part="%s" gate="G$1" x="%.2f" y="%.2f" rot="R0"/>'
                        % (esc(ref), 25.4 + col * 40.64, 254.0 - row * 40.64))
    nets_xml = []
    for name, pins in N:
        seg = ['<net name="%s" class="0">' % esc(name)]
        seen = set()
        for ref, pin in pins:
            if (ref, pin) in seen:
                continue
            seen.add((ref, pin))
            seg.append('<pinref part="%s" gate="G$1" pin="%s"/>' % (esc(ref), esc(pin)))
        seg.append("</net>")
        nets_xml.append("\n".join(seg))

    # Eagle 要求标准层齐全（封装里的 smd layer="1" 依赖它），否则导入器可能直接拒收
    _std = []
    for i in range(1, 17):
        _std.append((i, "Top" if i == 1 else ("Bottom" if i == 16 else "Route%d" % i),
                     4 if i == 1 else 16, 1,
                     "yes" if i in (1, 16) else "no", "yes"))
    _std += [
        (17, "Pads", 4, 1, "yes", "yes"), (18, "Vias", 4, 1, "yes", "yes"),
        (19, "Unrouted", 9, 1, "yes", "yes"), (20, "Dimension", 9, 1, "yes", "yes"),
        (21, "tPlace", 5, 1, "yes", "yes"), (22, "bPlace", 5, 1, "no", "yes"),
        (23, "tOrigins", 4, 1, "no", "yes"), (24, "bOrigins", 4, 1, "no", "yes"),
        (25, "tNames", 7, 1, "yes", "yes"), (26, "bNames", 7, 1, "no", "yes"),
        (27, "tValues", 7, 1, "yes", "yes"), (28, "bValues", 7, 1, "no", "yes"),
        (29, "tStop", 5, 1, "no", "yes"), (30, "bStop", 5, 1, "no", "yes"),
        (31, "tCream", 5, 1, "no", "yes"), (32, "bCream", 5, 1, "no", "yes"),
        (33, "tFinish", 5, 1, "no", "yes"), (34, "bFinish", 5, 1, "no", "yes"),
        (35, "tGlue", 5, 1, "no", "yes"), (36, "bGlue", 5, 1, "no", "yes"),
        (37, "tTest", 5, 1, "no", "yes"), (38, "bTest", 5, 1, "no", "yes"),
        (39, "tKeepout", 5, 1, "no", "yes"), (40, "bKeepout", 5, 1, "no", "yes"),
        (41, "tRestrict", 5, 1, "no", "yes"), (42, "bRestrict", 5, 1, "no", "yes"),
        (43, "vRestrict", 5, 1, "no", "yes"), (44, "Drills", 5, 1, "yes", "yes"),
        (45, "Holes", 5, 1, "yes", "yes"), (46, "Milling", 5, 1, "yes", "yes"),
        (47, "Measures", 5, 1, "yes", "yes"), (48, "Document", 5, 1, "yes", "yes"),
        (49, "Reference", 5, 1, "no", "yes"), (51, "tDocu", 5, 1, "no", "yes"),
        (52, "bDocu", 5, 1, "no", "yes"),
        (90, "Modules", 5, 1, "no", "no"), (91, "Nets", 2, 1, "yes", "yes"),
        (92, "Busses", 1, 1, "yes", "yes"), (93, "Pins", 9, 1, "yes", "no"),
        (94, "Symbols", 4, 1, "yes", "yes"), (95, "Names", 7, 1, "yes", "yes"),
        (96, "Values", 7, 1, "yes", "yes"), (97, "Info", 17, 1, "yes", "yes"),
        (98, "Guide", 6, 1, "yes", "no"), (99, "Docu", 7, 1, "yes", "yes"),
    ]
    LAYERS = "\n".join(
        '<layer number="%d" name="%s" color="%d" fill="%d" visible="%s" active="%s"/>'
        % (n, nm, c, f, v, a) for n, nm, c, f, v, a in _std)

    doc = f"""<?xml version="1.0" encoding="utf-8"?>
<eagle version="9.6.2">
<drawing>
<settings>
<setting alwaysvectorfont="no"/>
<setting verticaltext="up"/>
</settings>
<grid distance="2.54" unitdist="mm" unit="mm" style="lines" multiple="1" display="no"
 altdistance="0.025" altunitdist="inch" altunit="inch"/>
<layers>
{LAYERS}
</layers>
<schematic xreflabel="%F%S/%N%S" xrefpart="/%S.%C%R">
<libraries>
<library name="ddcj" descr="{esc(libdesc)}">
<packages>
{chr(10).join(pkg_xml)}
</packages>
<symbols>
{chr(10).join(sym_xml)}
</symbols>
<devicesets>
{chr(10).join(ds_xml)}
</devicesets>
</library>
</libraries>
<attributes/>
<variantdefs/>
<classes>
<class number="0" name="default" width="0" drill="0">
<clearance class="0" value="0"/>
</class>
</classes>
<parts>
{chr(10).join(parts_xml)}
</parts>
<sheets>
<sheet>
<plain/>
<instances>
{chr(10).join(inst_xml)}
</instances>
<busses/>
<nets>
{chr(10).join(nets_xml)}
</nets>
</sheet>
</sheets>
</schematic>
</drawing>
</eagle>
"""
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    open(out_path, "w", encoding="utf-8").write(doc)
    return len(doc)


VERS = ["v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13"]
DESC = {
    "v1": "底板全量 + CSI 基础版（三路 LDO，最小可用）",
    "v2": "修 v1：DVDD 改 DCDC、电源使能时序、ESD、AVDD 磁珠、MCLK 电平匹配",
    "v3": "补齐官方强制项：每轨双去耦、测试点、第二 I2C 总线、座子多点地",
    "v4": "收敛：AF 电源磁珠隔离预留、控制信号 ESD、完整可靠性防护",
    "v5": "扩展：双摄（4lane 拆 2lane+2lane），独立电源/复位/时钟/I2C2",
    "v6": "收敛：修 v5 遗留（CLK1 悬空/ESD 只覆盖 lane0/MCLK 电平匹配），全需求满足",
    "v7": "扩展：供电优化（硬件 RC 上电时序+DCDC 软启动）+ 可靠性防护（TVS/屏蔽地）",
    "v8": "AI+门禁扩展：v7 双摄 + 音频(ES8388+扬声器+咪头) + 继电器门禁 + IR 补光(光敏自动切换)",
    "v9": "修 v8 双摄 lane 冲突：cam0 改 2-lane(D0/D1+CLK0)，cam1 独占 D2/D3+CLK1(2+2 拆分)，其余同 v8",
    "v10": "真实基本版（回归 01/02）：单 CSI 预留 + 隔离 RS485(ADM2483+B0505S) + 语音播报(I2S 功放可选)，去掉双摄/门禁/IR/编解码",
    "v11": "AI 版：本期确定做 AI，SoM 换 定昌 DC-COY568B（1 TOPS，4x80pin/45x70）；电气同 v10，单 CSI，隔离 RS485",
    "v12": "双网口版：v11 + 第二网口（U9 RTL8211F + JRJ2，独立 RGMII 直连上位机/站内网络），并修正以太网串阻被旁路的问题",
    "v13": "通用底板版（不决定 AI）：SoC/PHY2/CSI 全部摘成可选位，只画与核心板选型无关的公共电路（电源树/U25+隔离RS485/DSI屏/TF/USB/EEPROM/看门狗/复位按键/状态灯），选型定了再叠 v11 或 v12",
}

# v10：用隔离 RS485 替换底板原有的非隔离 SP3485 方案
DROP_P10 = {"U6", "RA", "RB", "RPU", "RPD", "RT", "JP1", "D4", "CM1"}
DROP_N10 = {"LCD_485+", "LCD_485-", "A_NET", "B_NET", "TERM2",
            "485_TX", "485_RX", "485_DE"}

# v13：通用底板 —— 把所有"随核心板选型而变"的器件摘掉，只留公共电路。
# 拆成两组，是为了说明"哪些是选型相关的、哪些是真通用的"。
#   V13_DROP_SOM  : 整颗 SoM（模块本体随 3562J/3568J 换，引脚数 3x80 vs 4x80）
#   V13_DROP_PHY2 : 第二网口套件（只有 定昌 DC-COY568B 双 GMAC 才用得上）
#   V13_DROP_CSI  : 摄像头（单 CSI 在 3562J/3568J 上都在，但模组型号未定）
#   V13_DROP_I2S  : 音频（3562J/3568J 都有 I2S，属公共项，本期先不做）
V13_DROP_SOM = {"JSOM", "JSOMC", "JSOMI2S", "JSOM2"}
V13_DROP_PHY2 = {"U9", "JRJ2", "Y2", "CY3", "CY4", "CD3", "CD4",
                 "RTX20", "RTX21", "RTX22", "RTX23", "RTX2C", "RTX2E",
                 "RRX20", "RRX21", "RRX22", "RRX23", "RRX2C", "RRX2D",
                 "RB5", "RB6", "RB7", "RB8", "CBS2"}
V13_DROP_CSI = {"JCAM", "UCA1", "UCA2", "UCA3", "CVA1", "CVA2", "CVA3",
                "CVB1", "CVB2", "CVB3", "CVC1", "CVC2", "CVC3",
                "DEC1", "DEC2", "RCK1", "RCK2", "RPDN1", "CRS1", "CVAF",
                "FBC1", "FBC2", "LCA1", "RFB1", "RFB2",
                "RCSDA", "RCSCL", "RCSDA2", "RCSCL2",
                "TPC1", "TPC2", "TPC3", "TPC4"}
V13_DROP_I2S = {"UAMP", "CAMP1", "CAMP2", "CAMP3", "SPK1"}
V13_DROP = V13_DROP_SOM | V13_DROP_PHY2 | V13_DROP_CSI | V13_DROP_I2S

# 这些网络在 v13 里完全没有任何器件了，删掉；其余网络只是"少了某几个端点"，
# 保留（比如 ETH_TXD0 只剩串阻 pin1 和 SoC 两端，SoC 走了就只剩串阻 pin1，
# 那是给后续接了 SoM 之后自动补齐的位置，写进说明里）。
V13_DROP_NETS = {
    # 第二网口
    "ETH2_RXCLK", "ETH2_RXD0", "ETH2_RXD1", "ETH2_RXD2", "ETH2_RXD3",
    "ETH2_RXDV", "ETH2_TXCLK", "ETH2_TXD0", "ETH2_TXD1", "ETH2_TXD2",
    "ETH2_TXD3", "ETH2_TXEN",
    "ETH2_RXCLK_P", "ETH2_RXD0_P", "ETH2_RXD1_P", "ETH2_RXD2_P", "ETH2_RXD3_P",
    "ETH2_RXDV_P", "ETH2_TXCLK_P", "ETH2_TXD0_P", "ETH2_TXD1_P", "ETH2_TXD2_P",
    "ETH2_TXD3_P", "ETH2_TXEN_P",
    "MDI20P", "MDI20N", "MDI21P", "MDI21N",
    "MDI22P", "MDI22N", "MDI23P", "MDI23N",
    "XI2", "XO2", "CT2", "PGND2", "CHASSIS2",
    # 摄像头
    "CSI_CLKP", "CSI_CLKN", "CSI_D0P", "CSI_D0N", "CSI_D1P", "CSI_D1N",
    "CSI_D2P", "CSI_D2N", "CSI_D3P", "CSI_D3N",
    "CAM_MCLK", "CAM_MCLK_C", "CAM_PWDN", "CAM_RESET",
    "CAM_SCL", "CAM_SDA", "CAM_SCL2", "CAM_SDA2",
    "AVDD_CAM", "DOVDD_CAM", "DVDD_CAM",
    "EN_AVDD", "EN_DOVDD", "EN_DVDD",
    # 音频
    "I2S_BCLK", "I2S_DIN", "I2S_LRCK", "SPK_P", "SPK_N",
}


def strip_for_v13(P, N):
    """把 v12 收敛成"通用底板"：摘掉选型相关器件与只属于它们的网络。

    注意两点：
      1. 器件摘了之后，某些网络只剩变压器/PCB 侧的孤立端点（如 MDI0P 只剩
         U5 和 JRJ 两端，两端都还在，不算悬空），不需要额外处理。
      2. SoC 侧网络（DSI/ETH_TX/RX/SD/USB/TP/KEY...）在 SoM 摘掉后会变成
         "只有座子侧或只有串阻一侧"的网。这不是错误，是**已知的开口**，
         在 v13 的文档里逐条列出，等选型定了接回。
    """
    P2 = [p for p in P if p[0] not in V13_DROP]
    keep = set(p[0] for p in P2)
    N2 = []
    for nm, ps in N:
        if nm in V13_DROP_NETS:
            continue
        ps = [pr for pr in ps if pr[0] in keep]
        if not ps:
            continue
        N2.append((nm, ps))
    return P2, N2


# v13 里"必须给个默认态"的控制信号。
# 这些信号在 v12 由 SoM 驱动；SoM 摘掉后如果什么都不做：
#   LCD_PWREN  -> U4(屏 3V3 负载开关) 的 ON 悬空，屏可能不亮，且状态不确定
#   WDI        -> 看门狗喂狗端悬空，TPS3823 会一直复位，板子起不来
#   RESETN     -> 复位链输入端悬空
# 因此在 v13 里各挂一个"到 +3V3 的上拉 + 一个 2P 跳线/焊盘位"，
# 使底板**单独上电即可点亮屏、看门狗可被手动屏蔽**，等 SoM 接回后跳线断开、
# 改由 SoC GPIO 驱动。这样 v13 才是一块"能独立验证的板"，不是半张图。
V13_PULLUPS = [
    # (网络名, 电阻位号, 阻值, 跳线位号, 跳线说明)
    ("LCD_PWREN", "RPU_LCD", "100k", "JP_PWR", "屏电源使能：短接=常开（无 SoC 时点亮屏）"),
    ("WDI", "RPU_WDI", "100k", "JP_WDI", "看门狗喂狗：短接=屏蔽看门狗（无 SoC 时防复位）"),
    ("RESETN", "RPU_RST", "100k", "JP_RST", "复位链：短接=人工复位入口"),
]


def apply_v13_pullups(P, N):
    """给 v13 的三条关键控制信号补上拉与跳线位，避免"没有 SoC 就起不来"。

    接法（典型 3 脚跳线省掉，这里用 2P + 上拉，最省器件）：
        NET ──┬── RPU(100k) ── +3V3
              └── 负载端（U4.ON / U8.WDI / 复位链）
    短接跳线 = 把 NET 经 0Ω/直接接到 +3V3 → 功能强制常开；
    跳线断开 = 保持上拉，等 SoM 的 GPIO 接管。
    """
    out_parts = list(P)
    out_nets = []
    for nm, ps in N:
        out_nets.append([nm, list(ps)])

    idx = {nm: i for i, (nm, _) in enumerate(out_nets)}
    for net_name, rref, rval, jref, _desc in V13_PULLUPS:
        out_parts.append((rref, "R", rval, "R0402"))
        out_parts.append((jref, "TERM2", "JUMPER-2P", "TERM-2P"))
        if net_name not in idx:
            out_nets.append([net_name, [(rref, "1"), (jref, "1")]])
            idx[net_name] = len(out_nets) - 1
        else:
            out_nets[idx[net_name]][1].append((rref, "1"))
            out_nets[idx[net_name]][1].append((jref, "1"))
        # 上拉另一端与跳线另一端都接 +3V3
        if "+3V3" not in idx:
            out_nets.append(["+3V3", []])
            idx["+3V3"] = len(out_nets) - 1
        out_nets[idx["+3V3"]][1].append((rref, "2"))
        out_nets[idx["+3V3"]][1].append((jref, "2"))

    out_nets = [(nm, ps) for nm, ps in out_nets if ps]
    return out_parts, out_nets

if __name__ == "__main__":
    want = sys.argv[1:] or VERS
    base = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "..", "03_Linux显控模块", "源文件")
    for v in want:
        pc, nc = cam(v)
        if v in ("v10", "v11", "v12", "v13"):
            # 用隔离 RS485 替换底板的非隔离 SP3485 方案
            P = [p for p in P_BASE if p[0] not in DROP_P10] + pc
            Nn = []
            for nm, ps in N_BASE:
                if nm in DROP_N10:
                    continue
                ps = [pr for pr in ps if pr[0] not in DROP_P10]
                Nn.append((nm, ps))
            N = Nn + nc
        else:
            P = list(P_BASE) + pc
            N = list(N_BASE) + nc

        if v in ("v11", "v12"):
            # AI 版：SoM 换成 定昌 DC-COY568B
            P = [(r, s, ("定昌 DC-COY568B" if s in ("J_SOM", "SOMCAM", "SOMI2S", "SOMETH2") else val), pkg)
                 for (r, s, val, pkg) in P]

        if v == "v12":
            N = fix_eth_series(N)

        if v == "v13":
            # 通用底板：从 v12 出发（含串阻修正），摘掉选型相关器件，
            # 再给关键控制信号补上拉/跳线位，使底板可独立上电验证
            N = fix_eth_series(N)
            P, N = strip_for_v13(P, N)
            P, N = apply_v13_pullups(P, N)
        out = os.path.normpath(os.path.join(base, "DDCJ-LINUX_V100_%s.sch" % v))
        n = emit(SY, P, N, out, "DDCJ-LINUX_V100 %s" % v)
        print("%s  %6d bytes  器件 %3d  网络段 %3d" % (v, n, len(P), len(N)))
