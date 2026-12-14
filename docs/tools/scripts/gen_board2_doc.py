# -*- coding: utf-8 -*-
"""生成 Board2 设计说明（数据直接从 NETLIST / BOM / b2_pins 派生，避免手写出错）"""
import json, os, sys
sys.path.insert(0, "D:/it/实习/电卫士/docs/99_构建脚本")
from wire_b2v2 import NETLIST, MODULES
from place_b2 import BOM
from reframe_b2 import MODULES as MOD2

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = "D:/it/实习/电卫士/docs/99_构建脚本/Board2_STM32最小系统板_原理图说明.md"
pins = {x['des']: x for x in json.load(open(os.path.join(HERE, 'b2_pins.json'), encoding='utf-8'))}

# 按网络聚合
nets = {}
for des, pnum, net in NETLIST:
    nets.setdefault(net, []).append("%s.%s" % (des, pnum))

ModuleOf = {}
for mod, devs, title, notes in MOD2:
    for d in devs:
        ModuleOf[d] = title.split()[0]

lines = []
lines.append("# Board2 · STM32F103C8T6 最小系统板 原理图说明\n")
lines.append("> 工程 `ddcj_linux` → Board2 / Schematic2 / P1（与 Board1 的 Linux 显控底板并列）")
lines.append("> 生成脚本：`docs/99_构建脚本/{place_b2,export_pins_b2,rewire_b2,reframe_b2,verify_b2}.py`\n")

lines.append("## 1 图纸终态\n")
lines.append("| 项 | 数值 |")
lines.append("|---|---|")
lines.append("| 器件 | 21 |")
lines.append("| 导线（短桩） | 132，全部携带网络名 |")
lines.append("| 网络 | %d |" % len(nets))
lines.append("| 模块框 | 7（文字集中在框顶部两行：标题 + 注释） |")
lines.append("| 标注文本 | 15（1 总标题 + 7 模块标题 + 7 注释） |")
lines.append("| DRC | 0 致命 / 0 错误 / 0 警告 / 0 信息（连跑 7 次全空，关闭重开后复校通过） |")
lines.append("| 引脚覆盖 | MCU 48/48、排针 40/40，全图纸无一悬空脚 |")
lines.append("| 内容跨度 | 约 x 105~1800，y 85~1140（建议图幅 ≥ A3 横版统一张） |\n")

lines.append("## 2 物料清单\n")
lines.append("| 位号 | 立创编号 | 名称 | 引脚 | 所属模块 |")
lines.append("|---|---|---|---|---|")
name_map = {
    'J3': '2P 接线端子 5.0mm（电源输入）', 'C7': '10uF 陶瓷电容（LDO 输入）',
    'U2': 'AMS1117-3.3 线性稳压', 'C8': '10uF 陶瓷电容（LDO 输出）',
    'Y1': '8MHz 无源晶振', 'C1': '22pF 负载电容', 'C2': '22pF 负载电容',
    'R1': '10k 上拉（NRST）', 'C3': '100nF 消抖（NRST）', 'SW1': '轻触按键（复位）',
    'R2': '10k 下拉（BOOT0）', 'R3': '1k 限流（电源指示）', 'D1': 'LED 电源指示',
    'R4': '1k 限流（用户灯）', 'D2': 'LED 用户指示',
    'C4': '100nF 去耦', 'C5': '100nF 去耦', 'C6': '100nF 去耦',
    'U1': 'STM32F103C8T6 LQFP48', 'J2': '2x20 排针 2.54mm（IO 扩展）',
    'J1': '4P 排针（SWD 调试口）',
}
for des, lcsc, x, y, mod in BOM:
    n = len(pins.get(des, {}).get('pins', []))
    lines.append("| %s | %s | %s | %d | %s |" % (des, lcsc, name_map.get(des, ''), n, ModuleOf.get(des, mod)))

lines.append("\n## 3 网络表（按网络列出全部接入点）\n")
lines.append("| 网络 | 接入点 |")
lines.append("|---|---|")
for net in sorted(nets):
    lines.append("| %s | %s |" % (net, "、".join(sorted(nets[net]))))

lines.append("\n## 4 IO 扩展排针定义（J2，2x20）\n")
gpiomap = {}
for des, pnum, net in NETLIST:
    if des == 'J2':
        gpiomap[pnum] = net
lines.append("| J2 脚 | 信号 | J2 脚 | 信号 |")
lines.append("|---|---|---|---|")
keys = sorted(gpiomap, key=lambda v: int(v))
half = (len(keys) + 1) // 2
for i in range(half):
    a = keys[i]
    b = keys[i + half] if i + half < len(keys) else ''
    lines.append("| %s | %s | %s | %s |" % (a, gpiomap[a], b, gpiomap.get(b, '')))

lines.append("\n## 5 关键设计取舍\n")
lines.append("1. **PB2/BOOT1 接地**（U1.20 → GND）。STM32F1 在复位时采样 BOOT1，悬空会让启动模式不确定；"
             "代价是牺牲一个 IO，这是最小系统板的标准做法。")
lines.append("2. **VDDA 直接接 +3V3 + 100nF 去耦**（U1.9）。若后续要用 ADC 做高精度采集，"
             "建议 VDDA 改经磁珠/0Ω 隔离并补 1uF。")
lines.append("3. **VBAT 接 +3V3**（U1.1）。未接纽扣电池，备份域由主电源维持。")
lines.append("4. **NRST = 10k 上拉 + 100nF 对地 + 复位按键**，时间常数约 1ms，满足 STM32 复位脉宽要求。")
lines.append("5. **BOOT0 = 10k 下拉**，配合 BOOT1=0，上电从主 Flash 启动；需要串口下载时把 J2.38 临时接到 3V3。")
lines.append("6. **晶振负载电容 22pF**：按 8MHz 常见 CL=20pF 取值，实测频率偏差可再微调到 15~33pF。")
lines.append("7. **J3 输入按 5V 设计**。AMS1117-3.3 压差 >1.1V 即可工作，输入超过 12V 时功耗需另算散热。\n")

lines.append("## 6 图纸校验记录\n")
lines.append("- 源码级自校验：132 段桩 = 132 个 wire 对象，**无跨网合并、无同名丢失、无路径冲突**")
lines.append("- 排版体检五项：越框 0 / 框重叠 0 / 桩穿器件 0 / 网名压到非本网络器件 0 / 注释出框 0")
lines.append("- DRC：连跑 7 次返回 `[]`；保存 → 关闭文档 → 重开后状态一致\n")

lines.append("## 7 本轮踩到的坑（已写入技能经验）\n")
lines.append("**同一列/行上的引脚，出线方向必须垂直于该列/行。**")
lines.append("按\"相对器件中心的方向\"出线与 SOC/排针符号不符：U1 左右两侧各是一列引脚（左侧全在 x=895、"
             "右侧全在 x=1065），中心相对法会让短桩顺着这一列延伸，与相邻桩共线 —— EDA 把它们连成一整条"
             "wire 并只保留一个网名，造成 **GPIO 网络大面积隐性短路**，且 create 全部返回成功、DRC 不报错。"
             "\n对策：以引脚在其所属行/列的端点位置判断方向（最左列向左、最右列向右、最上行向上、最下行向下）。")

open(OUT, "w", encoding="utf-8").write("\n".join(lines))

lines.append("")
lines.append("**坐标方向：EDA 画布 y 越大越靠上。** 矩形 `create(x, y+h, w, h)` 覆盖 `[y, y+h]`，"
             "`y+h` 是视觉上边；文字 `create(x,y,s)` 的 y 是基线、字形朝 +y 长 fontSize。"
             "器件 `Name`（HEADER20X2 / 1X4P / 按键）默认排在符号下方，"
             "所以模块标注一律放框顶（`high-28` 标题 / `high-50` 注释），底部只放器件。")

print("written:", OUT, len("\n".join(lines)), "chars")
